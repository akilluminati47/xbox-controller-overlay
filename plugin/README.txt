Gamepad Background Input 1.0.0, an OBS plugin for Windows (64-bit)
https://github.com/akilluminati47/xbox-controller-overlay

OBS's browser only gets controller input while OBS is the focused window,
so controller overlays freeze the moment you click into a game. This plugin
keeps them live: while OBS is in the background it fills in the controller
state from XInput. While OBS is focused, nothing changes.

It runs only inside OBS and only reads the controller. It creates no virtual
controller and sends nothing to your games.

INSTALL
  1. Close OBS.
  2. Unzip this whole download.
  3. Run install.cmd. If Windows SmartScreen asks, choose More info, then
     Run anyway.
  4. Start OBS.

  Or by hand: copy the gamepad-background-input folder into
  C:\ProgramData\obs-studio\plugins\

CHECK IT'S RUNNING
  In OBS: Help, Log Files, View Current Log. Look for lines starting with
  [gamepad-background-input].

UNINSTALL
  Close OBS and run uninstall.cmd, or delete
  C:\ProgramData\obs-studio\plugins\gamepad-background-input

NOTES
  Needs OBS 33 or newer on 64-bit Windows. On OBS 32 or older, put the DLL
  in a bin\64bit folder inside the plugin folder instead.
  Works with Xbox-style (XInput) controllers. With several connected, it
  feeds the first one.
