# Story Reset

An optional MafiaModLoader example for retail and Mafia-RE. Select the profile you want to replay, open
**Reset Story Saves** in the main menu and confirm after checking the profile name. Then choose
**New Game**. The in-game **Load Game** list fills with the checkpoints from the new run as you play.

The reset preserves the profile, settings, car and Free Ride unlocks, Free Ride saves and other profiles.
It moves the selected profile's story slots and their associated mod save files into a new
`story-reset-<profile>-<date>-<time>-<suffix>/` folder under the active save directory. The
confirmation page shows the name after a successful reset. Close Mafia before copying the files back
into the parent directory. Back up any new story slots before replacing them. The SDK's `save_dir`
selects the correct folder even on engines using a different name from `savegame`.

Build with `cmake --build --preset x86-release --target mod_story_reset`. Install
`build/x86/out/mml/mods/story_reset/` under the game's `mml/mods/` and set `"enabled": true` in the installed
`mod.json`. The example ships disabled. A live load adds the item the next time the main menu opens.

The mod uses the SDK's selected profile, mission identity and menu services. It matches numeric slots
000 through 569, the range before the stock Free Ride allocation, along with their `.mml` companions.
Those companions travel with their slots so a later checkpoint cannot inherit a stale copy. The move
uses a fresh directory on the same volume. If a move fails, completed moves are rolled back when
possible and the menu reports where to find any files that could not be moved back.
