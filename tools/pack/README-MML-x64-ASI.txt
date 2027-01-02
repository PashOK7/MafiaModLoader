MafiaModLoader for Mafia-RE x64
January 2027 local test build

CHOOSE ONE PACKAGE

Update-ASI  For the 25 December 2026 MML64 portable package when both
            winmm.dll and winmm.ini are absent from the game folder.
Update-Core For the same portable package with a custom wrapper, or if
            you want to keep starting through the existing CMD file.
Full-ASI    For a fresh install with the Mafia 2027 64-bit engine and
            original game data. Includes the three example mods.
Standalone-Addon
            For a separately staged Hf1 x64 game with mml\engine.json
            next to Game.exe. Do not mix with the MML64 packages.

Close the game. Keep a backup of the files you replace. The game,
game data, saves, and original engine distribution are not included.

UPDATING A PORTABLE INSTALLATION

1. Confirm that MML64\mml\engine.json exists under the game folder.
   The December 25 portable package is the base for these updates.
   A custom engine inventory needs a separate merge.
2. For ASI, check for winmm.dll and winmm.ini in the game folder.
   If either already exists, keep it and use Update-Core. Do not
   overwrite someone else's wrapper. Preserve the existing Win32
   MafiaModLoader.asi, dinput8.dll and mml folder.
3. Extract the chosen ZIP into the game folder. Merge MML64 in place.
   Do not delete the old folder. Update packages replace the MML x64
   engine, its inventory and the two Upscaler DLLs. They contain no
   mod.json, config.json, launcher.json, saves or other mod binaries.
   Keep an existing custom asi.json if you have one.
4. For ASI, run the usual Mafia64-Mods.exe for loose resources. The
   original Mafia64.exe and mafia64-deluxe7.exe also select their own
   variants. Run just one x64 variant at a time. For Update-Core, use
   your existing MML64 CMD as before. No new launcher is needed.
5. Check MML64\mml\logs\mml.log for "Upscaler binary 0.3.3" when the
   Upscaler mod is enabled. Its old manifest may still say 0.3.2.
   User settings live in MML64\mml\data. Keep them across updates.

FRESH INSTALL

Use Full-ASI only if there is no existing MML64 folder. Check the same
two winmm filenames first. Extract beside Mafia64-Mods.exe. Start that
launcher to use loose files. The archive enables LoadRemover, FPS Unlock
and Upscaler. Frame generation and on-screen DLSS messages default to off.
The default DLAA preference falls back to native-size FSR on AMD.
No files from a previous retail installation need to be removed.

The original 2027 launchers check their required retail files, including
Game.exe. An LAA-modified retail executable can fail their checks. This
plugin does not change those checks. If your old CMD works, keep it.
The inner game requires the engine's --steam-menu argument for the menu.
With the ASI installed you can also use a Windows shortcut targeting
Mafia64ModsGame.exe with --steam-menu and the game folder as Start in.
The old CMD selects its own private runtime without a second host.

DISABLE AND RESTORE

Close the game. Rename MML64\mml to MML64\mml.off to disable MML x64.
Use the normal distribution launcher. Restore the original folder name
to enable it. Leave the separate retail mml folder alone. For standalone
Hf1, the selected folder is mml beside its x64 Game.exe. With that layout
use Game.exe --steam-menu. A managed lab launcher may require its marker.

To remove the ASI route only, remove the winmm.dll and winmm.ini supplied
by this package and the corresponding MafiaModLoader64.asi. Restore any
backups before reverting the core update. Do not remove other ASI plugins.

COMPATIBILITY AND SUPPORT

The ASI is a native x64 plugin for Ultimate ASI Loader v10.1.4. The plugin
selects MML's private DXVK renderer through a process-local engine option.
Original engine files stay in place. Custom renderers, arbitrary Win32
ASI plugins and mods with direct addresses need individual testing.
For an existing compatible x64 ASI host, the optional plugin path is
MML64\mml\MafiaModLoader64.asi. The ASI host must call InitializeASI
before renderer selection. Do not install two ASI hosts for one process.

F12 switches only to a compatible provider. Unsupported DLSS falls back
without rewriting your DLSS preference. Leave Frame Generation off for
the first test. You can compare the same save with native rendering.
With the game closed, back up MML64\mml\data\antialiasing\config.json
if present. Keep the existing JSON keys and set "method" to 0 for Off,
1 for FSR or 2 for DLSS. Set "frame_gen" to 0 to disable generation.
If the file is absent, a minimal test file contains {"method":0}.
An optional "fsr_version" setting selects the AMD upscaler. Leave it at
0 for automatic selection. For a comparison with an older provider, keep
"method" at 1 and set "fsr_version" to 3. Use 4 only for an explicit
4.x test. The requested version must be listed by the AMD SDK on this
device. An unavailable choice returns to native rendering. Restore 0
for automatic selection. Look for "FSR first composite" in mml.log to
see which provider actually produced a frame. Restore your previous
settings when done.

Hardware DLSS Frame Generation and the full 26-mod set still need a
matching machine for verification. A successful session does not rule
out another crash.

If a crash recurs, keep mml.log and mml.prev.log from MML64\mml\logs
before launching again. Keep the matching MML64\mml\crash folder if
present. Note the save, transition, GPU driver, selected preset, Frame
Generation setting and mod list. Review any private material before
sharing a diagnostic file.

Ultimate ASI Loader and license
https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/tag/v10.1.4
See the licenses folder inside the selected mml directory.
