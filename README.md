# vx-ace-mod-loader

Loads Ruby mods into RPG Maker VX Ace games (BLACK SOULS and BLACK SOULS II)
by injecting `ModPayload.dll` into a suspended `Game.exe` process.

## Build

Requires 32-bit MinGW-w64 and CMake:

```powershell
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
```

Output: `build/vxamod.exe` and `build/ModPayload.dll`.

## Usage

Copy both binaries into the game folder (next to `Game.exe`), then:

```powershell
.\vxamod.exe run Game.exe --console
```

`vxamod.exe` can also be installed in a directory listed in `PATH` together
with `ModPayload.dll`. In that case run it from anywhere:

```powershell
vxamod run "C:\Games\BLACK SOULS\Game.exe" --console
```

Paths are resolved as follows:

- **Mods** — `<game exe folder>\Mods` by default, i.e. **each game keeps its
  own mods**. Override with `--mods <dir>`.
- **ModPayload.dll** — first next to `vxamod.exe`, then in the game folder,
  then via `PATH`. Override with `--dll <path>`.
- The current working directory does not matter. Quote paths containing spaces.

Run `vxamod --help` for the full option list.

After editing the C++ sources, rebuild and copy both binaries into that single
PATH directory — this is the only place that needs updating.

## Mods

Each subfolder of `Mods/` is a mod. Everything is auto-discovered; an optional
`mod.toml` only controls ordering and enable/disable:

```toml
[mod]
id = "example"
name = "Example Mod"
enabled = true          # set to false to skip this mod

[load]
scripts = [             # explicit order; omit to load scripts/*.rb sorted
    "Scripts/core.rb",
    "Scripts/main.rb"
]
```

- `scripts/*.rb` — evaluated in the loader's binding. Without `[load] scripts`,
  all `*.rb` files in that folder are loaded in alphabetical order.
- `Graphics/...` — overrides game graphics, e.g. `Graphics/Titles1/Book.png`
  replaces the game's own file. Intercepted via `Bitmap.new`. RGSS often
  requests a bare path such as `Graphics/Faces/Hero`; the loader therefore
  also probes `.png`, `.jpg`, `.jpeg` and `.bmp` automatically.
- `Audio/...` — overrides sounds, e.g. `Audio/SE/Absorb1.ogg`. Intercepted via
  `Audio.bgm_play/bgs_play/me_play/se_play` (`.ogg`, `.wav`, `.mid`, `.mp3`).
- `Data/*.rvdata2` — replaces database and map files, e.g.
  `Data/Actors.rvdata2` or `Data/Map001.rvdata2`. Works even when the game's
  data lives inside `Game.rgss3a`, since the mod copy is a real file on disk.
  This is a **full file replacement**; for small changes prefer the patch
  helpers below.

### Patching the database instead of replacing it

Mod scripts run after the database is loaded, so they can change single
entries in memory. Vanilla files stay untouched, and several mods can patch
different fields of the same entry (later mods override earlier ones):

```ruby
# Change only one field; everything else stays vanilla.
patch_actor(1, :name => "My Hero")

# Clone an existing item under a new id. The vanilla item is not modified.
item = add_item(:base => 1, :id => 200, :name => "New Item", :icon_index => 100)

# Point an actor at a graphic shipped by the mod (Graphics/Characters/MyHero.png).
set_actor_graphic(1, "MyHero", :character_index => 0, :face_index => 0)

# A whole new map without shipping Data/Map050.rvdata2.
add_map(:id => 50, :name => "New Area", :width => 30, :height => 22,
        :tileset_id => 1)
```

Available helpers: `patch_<kind>` / `add_<kind>` for `actor`, `item`, `weapon`,
`armor`, `skill`, `state`, `enemy`, `class`, `common_event`, `tileset`,
`animation` and `mapinfo` (both singular and plural names work, e.g.
`patch_actor` and `patch_actors`). `add_<kind>` copies the entry given by
`:base` (default `1`) with `Marshal`, assigns a new `:id`, and appends it.
There are also `patch_map(id, fields)`, `patch_system(fields)` and
`set_actor_graphic(id, file, options)`.

Graphics are additive by nature: a file with a **new name** in the mod is
simply available; a file with the **same path** overrides the vanilla one.
Slots are indices: `icon_index` refers to `Graphics/System/IconSet.png`, while
`character_index` / `face_index` refer to positions in a spritesheet. To add
an icon, ship an `IconSet.png` with extra icons appended and use the new index;
VX Ace spritesheets have a fixed grid, so new characters are added as new
files plus a database reference. See `examples/PatchMod`.

Scripts are evaluated with the loader's binding, so `dir` (the mod folder) and
`mod_info` (the parsed `[mod]` table, `{}` when absent) are available inside
them:

```ruby
puts "[#{mod_info['name'] || File.basename(dir)}] loaded!"
```

`puts` from mod scripts is mirrored into `%TEMP%\vxamod_ruby.log` and, with
`--console`, into the console as well.

Overrides are installed before the database is read, so even the initial
database load can be replaced. Mod scripts are loaded **after** the database is
ready, so `$data_actors`, `$data_system`, `$data_mapinfos` etc. are available
right at load time and can be modified. The first mod folder (alphabetically)
that contains a file wins.

## How it works

- The launcher starts `Game.exe` suspended, injects the payload with
  `CreateRemoteThread(LoadLibraryW)`, then resumes the main thread.
- The payload replaces the single `call [RGSSGameMain]` instruction in
  `Game.exe` (RVA `0x1c0a`, slot RVA `0x10014`) with a call to a naked
  trampoline. The trampoline saves all registers/flags, runs the bootstrap,
  restores state, and tail-jumps to the original function — so the packed
  RGSS DLL sees exactly the context it would without the hook.
- The bootstrap calls `RGSSEval` on the game's main thread and installs a
  Ruby `set_trace_func`. Once `Graphics` and `Scene_Base` exist (i.e. the game
  scripts have finished loading), the trace is removed and the overrides are
  installed.
- `load_data` is aliased to redirect `Data/*.rvdata2` to mod folders and to
  apply in-memory map patches; `Bitmap.new` / `Audio.*` are wrapped for
  `Graphics/` and `Audio/`. No native file-system hook is needed.
- Mod scripts are loaded when `Data/MapInfos.rvdata2` is read (the last database
  file VX Ace loads), so `$data_actors` and friends are already populated.
  `DataManager.load_database` is hooked as a secondary trigger for games that
  use it.

## Diagnostics

- `--console` allocates a console and mirrors payload/Ruby output there.
- `%TEMP%\vxamod_payload.log` — native hook log.
- `%TEMP%\vxamod_ruby.log` — Ruby bootstrap/mod loading log (includes
  per-script errors and backtraces).

## Notes

- RGSS301 embeds Ruby 1.9.2: APIs such as `File.write` do not exist. Use
  `File.open(path, "w") { |f| f.write(...) }` instead.
- The `RGSSGameMain` slot RVA above is shared by BLACK SOULS and BLACK SOULS II.
- Neither RGSS DLL imports `PeekMessage`; hooking it is not viable. RGSS also
  resolves WinAPI functions via `GetProcAddress` at load time, so IAT hooks on
  `user32` do not fire.
