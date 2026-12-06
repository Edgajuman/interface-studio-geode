# Interface Studio

Make Geometry Dash feel like your own. Interface Studio lets you reposition visible controls on a screen, mark individual controls to pulse with the game's audio, and save named layouts you can restore later.

## Install

Download the `.geode` build matching your game and Geode version from [Releases](https://github.com/Edgajuman/interface-studio-geode/releases). Place it in `geode/mods` and restart Geometry Dash.

- Geometry Dash **2.2091** — Geode **6.x**
- Geometry Dash **2.2081** — Geode **5.x**

## Use

Press **Ctrl + Q** to enter or leave layout mode. The current screen's movable controls are outlined. Click one to select it and drag it to a new position. Use the small toolbar to toggle audio pulse on the selected control, save the current screen as a named template, restore its original layout, or exit editing.

Pulse strength and sensitivity are available in the mod settings. The pulse follows the game's output audio and gently scales only controls you explicitly enable.

Layouts and templates are local to your Geometry Dash installation. They do not alter level data or upload anything.

## Supported screens

The editor scans the active scene for visible menu controls, including the main menu and in-game pause interfaces. Some third-party controls that redraw themselves continuously may not retain a moved position. Use **Restore** to return the current screen to its original layout.
