# Story Reset

An optional MafiaModLoader example for Mafia 1.0 and 1.2. Select the profile you want to replay, open
**Reset Story Saves** in the main menu and confirm after checking the profile name. Then choose
**New Game**. The in-game **Load Game** list fills with the checkpoints from the new run as you play.

The reset preserves the profile, settings, car and Free Ride unlocks, Free Ride saves and other profiles.
It moves the selected profile's story slots and their associated mod save files into a new
`savegame/story-reset-<profile>-<date>-<time>-<suffix>/` folder. The confirmation page shows the folder's
name after a successful reset. To restore its saves, close Mafia and copy the files from that folder into
`savegame/`. Back up any new story slots before replacing them.

Build with `cmake --build --preset x86-release --target mod_story_reset`. Install
`build/x86/out/mml/mods/story_reset/` under the game's `mml/mods/` and set `"enabled": true` in the installed
`mod.json`. The example ships disabled. A live load adds the item the next time the main menu opens.

The mod uses the SDK's selected profile, mission identity and menu services. It matches numeric slots
000 through 569, the range before the stock Free Ride allocation, along with their `.mml` companions.
Those companions travel with their slots so a later checkpoint cannot inherit a stale copy. The move
uses a fresh directory on the same volume. If a move fails, completed moves are rolled back when
possible and the menu reports where to find any files that could not be moved back.
