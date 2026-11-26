# Everything here is applied in memory after the game database is loaded.
# No Data/*.rvdata2 file needs to be shipped.

# Change one field of an existing actor; the rest stays vanilla.
patch_actor(1, :name => "Example Hero")

# Add a new item cloned from vanilla item 1. The vanilla item is untouched.
item = add_item(:base => 1, :id => 900, :name => "Example Item")

# Give actor 1 a graphic shipped in this mod:
#   Graphics/Characters/MyHero.png
#   Graphics/Faces/MyHero.png
# set_actor_graphic(1, "MyHero", :character_index => 0, :face_index => 0)

# Add an icon by appending it to Graphics/System/IconSet.png and using its
# index (the vanilla IconSet is otherwise left alone):
# patch_item(900, :icon_index => 100)

# Create a whole new map without an .rvdata2 file. Reach it with a transfer
# event pointing to map id 50.
# add_map(:id => 50, :name => "Example Area", :width => 30, :height => 22,
#         :tileset_id => 1)

vxa_log("[PatchExample] item 900 = #{item && item.name}")
