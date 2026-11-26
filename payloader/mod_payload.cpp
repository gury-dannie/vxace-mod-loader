// Injected into Game.exe before its main thread starts. Patches the single
// `call [RGSSGameMain]` instruction and uses RGSSEval to load Ruby mods once
// the game's own scripts have finished initializing.

#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using RGSSEval_t = int(__cdecl*)(const char*);

static std::string utf8_from_wide(const std::wstring& wide);

// Game.exe stores resolved RGSS exports in globals; RGSSGameMain lives here.
static const DWORD_PTR kGameMainSlotRva = 0x10014;

// Explicit COFF symbol name so the naked asm below can reference it.
extern "C" void** g_game_main_slot __asm__("_vxamod_slot");
void** g_game_main_slot = nullptr;
static RGSSEval_t p_RGSSEval = nullptr;
static bool g_console = false;
static HANDLE g_log_file = INVALID_HANDLE_VALUE;

// Mirrors messages to DebugView, the game console (--console) and a temp log.
static void log_msg(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
    if (g_console) { printf("%s\n", buf); fflush(stdout); }
    if (g_log_file == INVALID_HANDLE_VALUE) {
        char temp_dir[MAX_PATH];
        GetTempPathA(MAX_PATH, temp_dir);
        std::string log_path = std::string(temp_dir) + "vxamod_payload.log";
        g_log_file = CreateFileA(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (g_log_file != INVALID_HANDLE_VALUE) {
        SetFilePointer(g_log_file, 0, nullptr, FILE_END);
        DWORD written = 0;
        WriteFile(g_log_file, buf, static_cast<DWORD>(strlen(buf)), &written, nullptr);
    }
}

static std::wstring get_env_w(const wchar_t* name) {
    DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (!len) return L"";
    std::wstring value(len, L'\0');
    GetEnvironmentVariableW(name, value.data(), len);
    value.resize(len - 1);
    return value;
}

static void setup_console() {
    if (get_env_w(L"MODLOADER_CONSOLE") != L"1") return;
    if (!AllocConsole()) return;
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
    SetConsoleOutputCP(CP_UTF8);
    g_console = true;
    log_msg("[ModPayload] Console attached.");
}

static void signal_ready() {
    std::wstring name = get_env_w(L"MODLOADER_EVENT");
    if (name.empty()) return;
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str());
    if (event) { SetEvent(event); CloseHandle(event); }
}

static std::string ruby_string_literal(const std::string& value) {
    std::string escaped;
    for (char c : value) {
        if (c == '\'') escaped += "\\'";
        else escaped += c;
    }
    return "'" + escaped + "'";
}

// Builds the Ruby snippet evaluated on the game's main thread. It defers the
// actual loading until the game database is populated, so mod scripts can use
// $data_actors and friends at load time.
//
// An optional mod.toml supplies [mod] enabled and [load] scripts (explicit
// order). Without it, scripts/*.rb is used. Graphics/, Audio/ and Data/
// folders are always registered as overrides for the game's assets.
static std::string build_bootstrap() {
    std::string mods_dir = utf8_from_wide(get_env_w(L"MODLOADER_DIR"));
    if (mods_dir.empty()) mods_dir = "Mods";
    for (char& c : mods_dir) if (c == '\\') c = '/';

    return "$VXA_MODLOADER_DIR = " + ruby_string_literal(mods_dir) + "\n" + R"RUBY(
begin
  if ENV["MODLOADER_CONSOLE"] == "1"
    begin
      $stdout.reopen("CONOUT$", "w")
      $stderr.reopen("CONOUT$", "w")
      $stdout.sync = true
      $stderr.sync = true
    rescue Exception
    end
  end

  $vxa_log_path = File.join(ENV["TEMP"] || ENV["TMP"] || ".", "vxamod_ruby.log")
  def vxa_log(msg)
    begin
      File.open($vxa_log_path, "a") { |f| f.puts(msg.to_s) }
    rescue Exception
    end
  end

  # Mod scripts use plain `puts`. Mirror it into the log so it is visible even
  # without --console (the original still goes to the console when attached).
  begin
    module Kernel
      alias_method :vxa_modloader_orig_puts, :puts
      def puts(*args)
        vxa_log(args.map { |a| a.to_s }.join("\n"))
        vxa_modloader_orig_puts(*args)
      end
      private :puts
    end
  rescue Exception
  end

  vxa_log("[ModLoader] bootstrap entered")

  # --------------------------------------------------------------------------
  # Lightweight patch helpers.
  #
  # Mod scripts run after the database has been read, so they can change single
  # entries in memory instead of shipping a whole Data/*.rvdata2 file:
  #
  #   patch_actor(1, :name => "Hero")              # one field, rest stays vanilla
  #   add_item(:base => 1, :id => 200, :name => "New item")  # clone, don't replace
  #   add_map(:id => 50, :name => "New area")      # map without an .rvdata2 file
  #
  # Full Data/*.rvdata2 overrides below remain as an escape hatch for mods that
  # really do need to replace an entire file.
  # --------------------------------------------------------------------------

  def vxa_opt(opts, key)
    return nil unless opts.is_a?(Hash)
    opts.key?(key) ? opts[key] : opts[key.to_s]
  end

  def vxa_db(kind)
    case kind.to_sym
    when :actor, :actors       then $data_actors
    when :item, :items         then $data_items
    when :weapon, :weapons     then $data_weapons
    when :armor, :armors       then $data_armors
    when :skill, :skills       then $data_skills
    when :state, :states       then $data_states
    when :enemy, :enemies      then $data_enemies
    when :class, :classes      then $data_classes
    when :common_event, :common_events then $data_common_events
    when :tileset, :tilesets   then $data_tilesets
    when :animation, :animations then $data_animations
    when :mapinfo, :mapinfos   then $data_mapinfos
    else nil
    end
  rescue Exception
    nil
  end

  def vxa_patch_object(obj, attrs)
    return obj unless obj && attrs.is_a?(Hash)
    attrs.each do |key, value|
      setter = "#{key}="
      begin
        if obj.respond_to?(setter)
          obj.send(setter, value)
        else
          obj.instance_variable_set("@#{key}", value)
        end
      rescue Exception => e
        vxa_log("[Patch] could not set #{key}: #{e.class}: #{e.message}")
      end
    end
    obj
  end

  def vxa_patch_db(kind, id, attrs)
    list = vxa_db(kind)
    raise "[Patch] unknown database: #{kind}" unless list
    obj = list[id]
    raise "[Patch] #{kind} ##{id} not found" unless obj
    vxa_patch_object(obj, attrs)
    vxa_log("[Patch] #{kind} ##{id}: #{attrs.keys.join(', ')}")
    obj
  end

  def vxa_add_db(kind, opts)
    list = vxa_db(kind)
    raise "[Patch] unknown database: #{kind}" unless list
    base_id = vxa_opt(opts, :base)
    new_id  = vxa_opt(opts, :id)
    base = base_id ? list[base_id] : (list[1] || (list.respond_to?(:values) ? list.values.first : nil))
    raise "[Patch] base #{kind} ##{base_id || 1} not found" unless base
    new_id ||= if list.is_a?(Hash) then list.keys.max.to_i + 1 else list.size end
    obj = Marshal.load(Marshal.dump(base))
    obj.id = new_id if obj.respond_to?(:id=)
    attrs = {}
    opts.each do |key, value|
      attrs[key] = value unless key.to_s == "base" || key.to_s == "id"
    end
    vxa_patch_object(obj, attrs)
    list[new_id] = obj
    vxa_log("[Patch] added #{kind} ##{new_id} (copy of ##{base_id || 1})")
    obj
  end

  # Maps are loaded lazily. Generated maps are returned directly by load_data,
  # and patches are applied whenever the map is read (vanilla or generated).
  $vxa_generated_maps = {}
  $vxa_map_patches = {}

  def patch_map(id, attrs)
    ($vxa_map_patches[id] ||= []) << attrs
    map = $vxa_generated_maps[id]
    vxa_patch_object(map, attrs) if map
    vxa_log("[Patch] map ##{id}: #{attrs.keys.join(', ')}")
    nil
  end

  def add_map(opts)
    id = vxa_opt(opts, :id)
    raise "[Patch] add_map needs :id" unless id
    width  = vxa_opt(opts, :width)  || 20
    height = vxa_opt(opts, :height) || 15
    map = RPG::Map.new(width, height)
    attrs = {}
    skip = [:id, :width, :height, :name, :order, :parent_id]
    opts.each do |key, value|
      attrs[key] = value unless skip.include?(key.to_sym)
    end
    vxa_patch_object(map, attrs)
    ($vxa_map_patches[id] || []).each { |p| vxa_patch_object(map, p) }
    $vxa_generated_maps[id] = map
    info = ($data_mapinfos[id] ||= RPG::MapInfo.new)
    info.name = vxa_opt(opts, :name) || "Map #{id}"
    info.order = vxa_opt(opts, :order) unless vxa_opt(opts, :order).nil?
    info.parent_id = vxa_opt(opts, :parent_id) unless vxa_opt(opts, :parent_id).nil?
    vxa_log("[Patch] added map ##{id} (#{width}x#{height})")
    map
  end

  def patch_system(attrs)
    vxa_patch_object($data_system, attrs)
  end

  def set_actor_graphic(id, file, opts = {})
    attrs = { :character_name => file, :face_name => file }
    [:character_index, :face_index].each do |key|
      value = vxa_opt(opts, key)
      attrs[key] = value unless value.nil?
    end
    patch_actor(id, attrs)
  end

  { :actor => :actors, :item => :items, :weapon => :weapons, :armor => :armors,
    :skill => :skills, :state => :states, :enemy => :enemies, :class => :classes,
    :common_event => :common_events, :tileset => :tilesets,
    :animation => :animations, :mapinfo => :mapinfos }.each do |single, plural|
    Object.send(:define_method, "patch_#{single}") { |id, attrs| vxa_patch_db(single, id, attrs) }
    Object.send(:define_method, "patch_#{plural}") { |id, attrs| vxa_patch_db(single, id, attrs) }
    Object.send(:define_method, "add_#{single}") { |opts| vxa_add_db(single, opts) }
    Object.send(:define_method, "add_#{plural}") { |opts| vxa_add_db(single, opts) }
  end

  # Minimal TOML reader: sections, strings, booleans and string arrays
  # (including arrays spread over multiple lines).
  def vxa_parse_toml(path)
    data = {}
    section = nil
    pending_key = nil
    pending_values = []
    begin
      File.open(path, "r") do |f|
        f.each_line do |raw|
          # PowerShell's UTF-8 files start with a BOM, which would hide the
          # first [section] header from the parser.
          line = raw.sub("\uFEFF", "").strip
          if pending_key
            pending_values.concat(line.scan(/"([^"]*)"/).flatten)
            if line.include?("]")
              target = section ? (data[section] ||= {}) : data
              target[pending_key] = pending_values
              pending_key = nil
              pending_values = []
            end
            next
          end
          next if line.empty? || line[0, 1] == "#"
          if line[0, 1] == "[" && line[-1, 1] == "]"
            section = line[1..-2].strip
            data[section] ||= {}
            next
          end
          next unless line.include?("=")
          key, value = line.split("=", 2).map { |s| s.strip }
          if value[0, 1] == "[" && !value.include?("]")
            pending_key = key
            pending_values = value.scan(/"([^"]*)"/).flatten
          elsif value[0, 1] == "[" && value[-1, 1] == "]"
            parsed = value[1..-2].scan(/"([^"]*)"/).flatten
            if parsed.empty?
              parsed = value[1..-2].split(",").map { |s| s.strip.delete("\"") }
            end
          elsif value[0, 1] == "\"" && value[-1, 1] == "\""
            parsed = value[1..-2]
          elsif value.downcase == "true"
            parsed = true
          elsif value.downcase == "false"
            parsed = false
          else
            parsed = value
          end
          unless pending_key
            target = section ? (data[section] ||= {}) : data
            target[key] = parsed
          end
        end
      end
    rescue Exception => e
      vxa_log("[ModLoader] TOML error in #{path}: #{e.class}: #{e.message}")
    end
    data
  end

  $vxa_mod_dirs = Dir.glob(File.join($VXA_MODLOADER_DIR, "*")).select do |p|
    File.directory?(p)
  end.sort
  vxa_log("[ModLoader] found #{$vxa_mod_dirs.size} mod folder(s)")

  def vxa_find_asset(rel)
    return nil unless rel.is_a?(String)
    $vxa_mod_dirs.each do |dir|
      base = File.join(dir, rel)
      # RGSS appends an extension when Bitmap.new is given a bare path, so a
      # mod file named "Graphics/Faces/Hero.png" must match "Graphics/Faces/Hero".
      [base, base + ".png", base + ".jpg", base + ".jpeg", base + ".bmp"].each do |path|
        next unless File.file?(path)
        vxa_log("[ModLoader] graphic override: #{rel} -> #{path}")
        return path
      end
    end
    nil
  end

  def vxa_find_audio(rel)
    return nil unless rel.is_a?(String)
    $vxa_mod_dirs.each do |dir|
      base = File.join(dir, rel)
      [".ogg", ".wav", ".mid", ".mp3"].each do |ext|
        next unless File.file?(base + ext)
        vxa_log("[ModLoader] audio override: #{rel} -> #{base}")
        return base
      end
    end
    nil
  end

  # Route RGSS asset loads through the mod folders first.
  begin
    class Bitmap
      class << self
        alias_method :vxa_modloader_orig_new, :new
        def new(*args)
          if args[0].is_a?(String) && args[0] =~ /\AGraphics\//i
            alt = vxa_find_asset(args[0])
            args[0] = alt if alt
          end
          vxa_modloader_orig_new(*args)
        end
      end
    end

    module Audio
      class << self
        [:bgm_play, :bgs_play, :me_play, :se_play].each do |meth|
          begin
            alias_method "vxa_modloader_orig_#{meth}", meth
            define_method(meth) do |filename, *rest|
              alt = vxa_find_audio(filename)
              send("vxa_modloader_orig_#{meth}", alt || filename, *rest)
            end
          rescue Exception
          end
        end
      end
    end
    vxa_log("[ModLoader] asset overrides installed")
  rescue Exception => e
    vxa_log("[ModLoader] asset override setup failed: #{e.class}: #{e.message}")
  end

  # Route Data/*.rvdata2 loads through mod folders first. Our bootstrap runs
  # while Scripts.rvdata2 is being evaluated, i.e. before the database is read
  # — so even the initial database can be replaced.
  # MapInfos.rvdata2 is the last database file VX Ace reads; mods are loaded
  # right after it so $data_actors and friends are already populated.
  $vxa_load_mods = nil
  begin
    alias vxa_modloader_orig_load_data load_data
    def load_data(filename)
      # Maps built by add_map() win over any file, mod or vanilla.
      map_id = nil
      if filename.is_a?(String) && filename =~ /\AData\/Map(\d+)\.rvdata2\z/i
        map_id = $1.to_i
        return $vxa_generated_maps[map_id] if $vxa_generated_maps.key?(map_id)
      end

      chosen = filename
      if filename.is_a?(String) && filename =~ /\AData\//i
        $vxa_mod_dirs.each do |dir|
          path = File.join(dir, filename)
          next unless File.file?(path)
          vxa_log("[ModLoader] data override: #{filename} -> #{path}")
          chosen = path
          break
        end
      end
      result = vxa_modloader_orig_load_data(chosen)

      # patch_map() changes are applied to vanilla and mod maps alike.
      if map_id && result
        ($vxa_map_patches[map_id] || []).each { |attrs| vxa_patch_object(result, attrs) }
      end
      if filename.to_s =~ /\AData\/MapInfos\.rvdata2\z/i
        # The caller assigns $data_mapinfos only after load_data returns, but
        # mod scripts are loaded from inside this call. Publish it early so
        # add_map() and MapInfo patches can see it right away.
        $data_mapinfos = result
        $vxa_load_mods.call if $vxa_load_mods
      end
      result
    end
    vxa_log("[ModLoader] data override installed")
  rescue Exception => e
    vxa_log("[ModLoader] data override setup failed: #{e.class}: #{e.message}")
  end

  $vxa_mods_loaded = false
  loader = lambda do
    return if $vxa_mods_loaded
    $vxa_mods_loaded = true
    $vxa_mod_dirs.each do |dir|
      toml = File.join(dir, "mod.toml")
      cfg = File.file?(toml) ? vxa_parse_toml(toml) : {}
      mod_info = cfg["mod"] || {}
      load_cfg = cfg["load"] || {}

      next if mod_info["enabled"] == false
      
      v = mod_info.fetch('version', '0.0.0')
      puts "[Mod] #{mod_info['name'] || File.basename(dir)} v#{v} loaded!"

      scripts = load_cfg["scripts"]
      if scripts.is_a?(Array) && !scripts.empty?
        scripts = scripts.map { |s| File.join(dir, s) }
      else
        # Windows is case-insensitive, so one glob is enough.
        scripts = Dir.glob(File.join(dir, "scripts", "*.rb")).sort
      end

      vxa_log("[ModLoader] mod #{File.basename(dir)}: #{scripts.size} script(s)")
      scripts.each do |path|
        begin
          vxa_log("[ModLoader] loading #{path}")
          # eval with the loader's binding keeps `dir` and `mod_info` visible
          # to the script, so it can print its own name from mod.toml.
          source = File.open(path, "rb") { |f| f.read }
          source.force_encoding("UTF-8") if source.respond_to?(:force_encoding)
          eval(source, binding, path)
          vxa_log("[ModLoader] loaded #{path}")
        rescue Exception => e
          vxa_log("[ModLoader] ERROR in #{path}: #{e.class}: #{e.message}")
          vxa_log(e.backtrace.first(5).inspect)
        end
      end
    end
    vxa_log("[ModLoader] done")
  end

  # Primary trigger is the MapInfos load inside load_data above. This is a
  # secondary trigger for games that do call DataManager.load_database.
  $vxa_load_mods = loader
  $vxa_pending = true
  tr = lambda do |event, file, line, id, binding, klass|
    if $vxa_pending && defined?(Graphics) && defined?(Scene_Base)
      $vxa_pending = false
      begin
        set_trace_func(nil)
      rescue Exception
      end
      begin
        sc = DataManager.singleton_class
        sc.send(:alias_method, :vxa_modloader_orig_load_database, :load_database)
        sc.send(:define_method, :load_database) do
          vxa_log("[ModLoader] load_database called")
          vxa_modloader_orig_load_database
          loader.call
        end
        vxa_log("[ModLoader] waiting for database to load")
      rescue Exception => e
        vxa_log("[ModLoader] load_database hook failed: #{e.class}: #{e.message}")
        loader.call
      end
    end
  end

  begin
    set_trace_func(tr)
    vxa_log("[ModLoader] trace installed")
  rescue Exception => e
    vxa_log("[ModLoader] set_trace_func failed: #{e.class}: #{e.message}")
    loader.call
  end
rescue Exception => e
  vxa_log("[ModLoader] bootstrap error: #{e.class}: #{e.message}")
end
)RUBY";
}

static std::string utf8_from_wide(const std::wstring& wide) {
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string out(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

static RGSSEval_t resolve_eval() {
    if (p_RGSSEval) return p_RGSSEval;
    HMODULE rgss = GetModuleHandleW(L"RGSS301.dll");
    if (!rgss) rgss = GetModuleHandleW(L"RGSS300.dll");
    if (!rgss) return nullptr;
    p_RGSSEval = reinterpret_cast<RGSSEval_t>(GetProcAddress(rgss, "RGSSEval"));
    return p_RGSSEval;
}

static volatile bool g_work_done = false;

// Called from the trampoline on the main thread, before RGSSGameMain starts
// the game loop. RGSSEval must be called on this thread, not a worker.
extern "C" void DoWork() {
    log_msg("[ModPayload] DoWork called");
    if (g_work_done) return;
    g_work_done = true;

    if (RGSSEval_t eval = resolve_eval()) {
        std::string code = build_bootstrap();
        log_msg("[ModPayload] eval bootstrap (%u bytes)", static_cast<unsigned>(code.size()));
        log_msg("[ModPayload] eval -> %d", eval(code.c_str()));
    } else {
        log_msg("[ModPayload] ERROR: RGSSEval not found");
    }
}

// Preserves the exact register/stack state of the original `call [slot]` and
// tail-jumps to the real RGSSGameMain, so the packed function sees precisely
// the context it would have had without our hook.
extern "C" __attribute__((naked)) void Hooked_GameMain() {
    __asm__ volatile (
        "pushal\n\t"
        "pushfl\n\t"
        "call _DoWork\n\t"
        "popfl\n\t"
        "popal\n\t"
        // Double indirection: the slot holds the address of the function,
        // jumping to the slot itself would land in data.
        "movl _vxamod_slot, %eax\n\t"
        "jmp *(%eax)\n\t"
    );
}

// Replaces `FF 15 <slot>` (6 bytes) with `E8 <rel32> 90` — a call to the
// trampoline. Only Game.exe's executable sections are scanned.
static bool patch_game_main_call() {
    HMODULE exe = GetModuleHandleW(nullptr);
    auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(exe);
    auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS>(reinterpret_cast<BYTE*>(exe) + dos->e_lfanew);
    g_game_main_slot = reinterpret_cast<void**>(reinterpret_cast<BYTE*>(exe) + kGameMainSlotRva);

    auto* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        auto* start = reinterpret_cast<BYTE*>(exe) + section->VirtualAddress;
        size_t size = section->Misc.VirtualSize ? section->Misc.VirtualSize : section->SizeOfRawData;
        for (size_t off = 0; off + 6 <= size; ++off) {
            BYTE* site = start + off;
            if (site[0] != 0xFF || site[1] != 0x15) continue;
            DWORD_PTR target = 0;
            std::memcpy(&target, site + 2, sizeof(target));
            if (target != reinterpret_cast<DWORD_PTR>(g_game_main_slot)) continue;

            DWORD old;
            VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &old);
            INT32 rel = static_cast<INT32>(reinterpret_cast<BYTE*>(&Hooked_GameMain) - (site + 5));
            site[0] = 0xE8;
            std::memcpy(site + 1, &rel, 4);
            site[5] = 0x90;
            VirtualProtect(site, 6, old, &old);
            FlushInstructionCache(GetCurrentProcess(), site, 6);
            log_msg("[ModPayload] Patched Game.exe call at %p", site);
            return true;
        }
    }
    return false;
}

// Runs in a separate thread while the game's main thread is still suspended.
static DWORD WINAPI Worker(LPVOID) {
    setup_console();
    if (!patch_game_main_call()) {
        log_msg("[ModPayload] ERROR: could not patch the RGSSGameMain call site");
    }
    signal_ready();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hMod);
        HANDLE t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
