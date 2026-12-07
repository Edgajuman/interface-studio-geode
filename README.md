# Interface Studio

Customize Geometry Dash's menus without changing level data. Interface Studio moves, resizes and rotates buttons and text, adds audio-reactive pulse to individual elements, and stores separate layouts for each screen.

## Install

Download the `.geode` build matching your game and Geode version from [Releases](https://github.com/Edgajuman/interface-studio-geode/releases). Place it in `geode/mods` and restart Geometry Dash.

- Geometry Dash **2.2091** — Geode **6.x**
- Geometry Dash **2.2081** — Geode **5.x**

## Use

1. Press **Ctrl + Q**. Click an outlined button, title or text label and drag it to a new position. Cycle **Todo / Botones / Textos** if one element overlaps another.
2. Use **Transformar** to set width and height as percentages of the original size and enter an angle in degrees. **Pulso** toggles audio response without changing the saved size.
3. Choose **Listo** (or press the shortcut again) to keep the edits as that screen's default. Use **Plantillas** to save a named variant that you can apply on the same screen. **Restaurar elemento** resets only the selection; **Restaurar** resets the current screen without deleting templates.

Pulse strength and sensitivity are available in the mod settings. The pulse follows the game's output audio and gently scales only controls you explicitly enable.

Layouts and templates are local to your Geometry Dash installation. They do not alter level data or upload anything.

## Supported screens

The main menu, gameplay pause, editor pause and editor UI have separate layouts. Other menus use their own screen type. The editor handles visible menu buttons, native labels (such as the profile name) and the main game title. Graphics drawn directly by a third-party mod without a selectable UI node are outside its scope.
