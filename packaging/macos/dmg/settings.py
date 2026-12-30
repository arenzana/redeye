# dmgbuild settings for the Redeye installer image. Values come in with -D on the command line.
import os

app = defines["app"]
background = defines["background"]
volume_name = defines.get("volume_name", "Redeye")

format = "UDZO"
filesystem = "HFS+"
files = [app]
symlinks = {"Applications": "/Applications"}

# 28 pt taller than the picture for the title bar. The bottom 28 pt of the picture is left empty
# because Finder's path bar covers it when the user has it on.
window_rect = ((200, 160), (660, 448))
default_view = "icon-view"
show_toolbar = False
show_status_bar = False
show_pathbar = False
show_sidebar = False
show_tab_view = False
show_icon_preview = False
include_icon_view_settings = True
arrange_by = None
icon_size = 112
text_size = 13
label_pos = "bottom"
# Centers of the two icons; they sit on the tiles drawn in the background.
icon_locations = {
    os.path.basename(app): (180, 190),
    "Applications": (480, 190),
}
