# Save Health

Checks each Fallout 4 save after the game has finished it, keeps copies of the good ones, and warns you before mod data
is lost.
For Fallout 4 **1.10.163** with F4SE **0.6.23**.

**Early version.** It has passed its tests on made-up saves and in a stand-in for the game. It has not been run in the
real game or on real saves yet. Try it on copies first.

## What it does

- **After each save:** reads the finished file and checks that it is complete and its parts fit together. A damaged save,
  or one the game never finished, gives one line in the game. A good save shows nothing.
- **Backups:** a save that passes is copied together with its `.f4se` file, so the two always match. If a later save is
  damaged, the message says when the last good backup was made.
- **After loading:** if a plugin the save used is missing, it says how many saved records won't be in your next save.
- **The game's own warnings:** the game notices many problems while it saves and loads, and normally throws the messages
  away. Save Health writes them to the log, says which plugin each record belongs to, and counts repeats. One line shows
  in the game after a load, only if saved records were skipped.
- **In the log:** what each plugin stores, what grew since the save before, and whether F4SE's own file was written too.

It never changes or deletes one of your own saves or a setting, and it does not repair saves.
A save made while the game closes may not be checked before the game is gone; it is checked and copied when you load it.

"Good" means the file is complete and readable. It can't say whether a quest or a script is stuck.

## Install

Download `SaveHealth` from the newest successful run under **Actions**, or build it yourself (see below).

Put `Data\F4SE\Plugins\SaveHealth.dll` and `SaveHealth.ini` in your game folder, or install the folder as a mod in your
mod manager. To remove it, delete the two files. Nothing about it is stored in your saves.

Results are in `Documents\My Games\Fallout4\F4SE`:

- `SaveHealth.log`: for reading. The session before is in `SaveHealth_previous.log`.
- `SaveHealth.json`: the last 10 checks, for other programs (`formatVersion` 1).

Your Windows user name is left out of both. Character names, places and mod names are in them.

## Backups

They are in `Documents\My Games\Fallout4\Save Health Backups`, by character and then by date and time. To restore one,
close the game and copy **both** files from its folder to your saves folder.

- For each character the newest 5 are kept, and at most 2 GB for all characters together.
- Saves made shortly after each other are thinned out. Apart from the newest, the backups are about 10 minutes apart.
  Otherwise a few quicksaves in one fight would push out everything older.
- To keep one for good, rename its folder. Save Health only removes folders that still have the name it gave them.
- No backup is made if less than 1 GB of the disk would stay free. You are told once.

All of these numbers can be changed in `SaveHealth.ini`. `bKeepBackups=0` switches backups off.

## The game's own warnings

A plugin named next to a warning is the one the record belongs to. That isn't always the cause: a mod can change
another mod's record, and some of these warnings may be normal. How often each one appears in healthy games isn't known
yet.

This is the only part that changes the game's code: one instruction, in memory, at the start of the function that gets
these messages. The game's function still runs, with the same values. If that function doesn't look exactly as expected,
for instance because another plugin has changed it, Save Health leaves it alone, says so in the log, and does everything
else as usual. `bCollectWarnings=0` in `SaveHealth.ini` switches it off; then none of the game's code is changed.

## savecheck.exe

The same check without the game. It only reads.

    savecheck                          every save in Documents\My Games\Fallout4\Saves
    savecheck Save12.fos --details     what each plugin stores
    savecheck --compare old.fos new.fos
    savecheck <folder> --json out.json --report out.txt

You can also drag saves onto it. It prints the game's own save history if the save has one
(`bUseSaveGameHistory=1`). With that setting on, the game writes your Windows user name into the save itself. Save
Health hides it in what it shows, but anyone you give the save to can find it there. Exit code: 0 all good, 1 damaged, 2 not sure or unreadable, 3 wrong use.

## Results

| Result | Meaning |
| --- | --- |
| good | Every part is there, in order, and every record can be reached. |
| not sure | Something is there that this version doesn't know, or the save is from another game version. |
| damaged | The file is cut short, blank, or contradicts itself. |

## Build

    cmake -S . -B build -G "Visual Studio 17 2022" -A x64
    cmake --build build --config Release
    ctest --test-dir build -C Release -j 4

On Linux the same commands without `-G` and `-A` build `savecheck` and its tests; the plugin needs Windows or MinGW-w64.

- `src/core`: reads and checks a save. No game, no Windows needed.
- `src/core/backup.cpp`: writes and tidies up the backups.
- `src/core/warnings.cpp`: catches the game's warnings and makes them readable.
- `src/plugin`: the F4SE plugin. Everything it takes from the game is in `game.cpp`; the one change to its code is in
  `hook.cpp`.
- `tests/hook_tests.cpp`: the change to the code on its own, on a function built like the game's.
- `tests/fake_game.cpp`: runs the finished DLL the way F4SE does, at the game's real offsets.

## Sources

All code here was written for this project. The save layout and the game's offsets were worked out with the help of
[f4_decomp](https://github.com/momusdigital/f4_decomp), [F4SE](https://f4se.silverlock.org),
ReSaver (FallrimTools), xEdit and fo4-save-cleaner. No code was copied from them.
