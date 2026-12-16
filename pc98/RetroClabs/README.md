# RetroClab98

Menu for the two C-Lab PC-98 native recompilations — *Rusty* (1993) and
*Totsugeki! Mix* 突擊美少女 (1994) — in the RetroDOS style:
**menu F1 help, F2 per-game settings (before launch)**, launch confirmation, file detection.

## Thanks first

This stands on **karmasugar's [rusty-bin](https://github.com/karmasugar/rusty-bin)**
(MIT), the native recompilation framework both games are built with, and on
the sharing model of bringing your own game files. Thank you, karmasugar.
Thanks also to **Aaron Giles** for [ymfm](https://github.com/aaronsgiles/ymfm)
(BSD-3-Clause) and the **SDL** team (SDL3, zlib).

*Rusty* and *Totsugeki! Mix* are works of **C-Lab** (program/director:
Naoto Niida; music: Masahiro Kajihara and Kenichi Arakawa). Fan preservation,
unaffiliated, no endorsement. All rights belong to their owners.

## What this is / is not

This repository is the **menu only**: `RetroClab98.cpp` (native Win32,
no Python needed), build batch, and documentation. It contains **no game data, no ROMs, no posters,
and no built game executables**. You supply your own legally obtained
game files and engines built from
[tmix-bin](https://github.com/Yaowen0916/tmix-bin) / rusty-bin.

## Layout

```
RetroClab98.exe                    this menu (native Win32; build from
                                   RetroClab98.cpp, see build.bat)
rusty.exe  tmix.exe  SDL3.dll      engines you built (not in this repo)
FONT.ROM  ym2608_adpcm_rom.bin     your PC-98 ROMs (not in this repo)
Rusty.jpg  TMix.jpg                optional posters (376x531)
games/rusty/BOOT.COM               your Rusty files (BOOT.COM entry:
                                   sound drivers + logo + game)
games/tmix/TM.EXE                  your TMix files (drivers/logo built in)
RetroClab98.ini                    per-game menu-F2 settings (generated)
```

Rusty must start through `BOOT.COM`; skipping it means no music.
TMix starts through `TM.EXE` directly. The menu already does this.

## Menu (before launch)

The menu hides while a game runs, so menu F1/F2 and the in-game
F1/F2 speed keys below never conflict — they belong to different moments.

- ←/→ select, Enter launch (confirmation dialog; menu F2 can turn it off),
  1/2 direct launch, Esc quit. Gamepad: D-Pad/stick select, A/Start launch.
- **Menu F1** — help: controls, cheats, file layout, credits.
- **Menu F2** — per-game settings (adjust before launch), saved to `RetroClab98.ini` and passed to the
  engine through the environment variables it already reads:
  aspect 4:3 / 16:10 (`RUSTY_ASPECT`), window scale (`RUSTY_SCALE`),
  GPU/CPU renderer (`RUSTY_RENDERER`), starting filter (`RUSTY_FILTER`:
  `sharp` / `original` / `nearest` / `scanlines` / `xbrz` / `hqx` /
  `supereagle` / `crt` / `scalefx` — the complete list, not CRT only),
  god mode at start (`RUSTY_GODMODE`), mute (`RUSTY_MUTE`),
  skip startup logo (`RUSTY_NO_STARTUP`), launch confirmation.
  The menu-F2 page also shows detection status for engine, game entry,
  `FONT.ROM`, the YM2608 rhythm ROM, and the poster.

## In game (both games)

Arrows move, Z jump, X attack, Z+X special, direction+attack run,
Enter confirm, Esc original menu. Gamepad A=Z, X=X, Y=Z+X, B+direction run,
Start=Enter, Select=pause, RB/LB speed.

Cheats: Caps Lock toggles infinite health + MP kept full (press again to
cancel; MP refills repeatably while on), F8 MP max once, P pause, F10 filter cycle
(Original → xBRZ → hqx → Super Eagle → CRT → ScaleFX), in-game F1/F2 speed up/down,
F12 stage clear, F5/F4 snapshot save/load. Alt+Enter or F11 toggles fullscreen.

## Improvement classification

Every change is recorded in one of four classes (method borrowed from the
ReC98 project's layering; no code taken — that project has no license):

- **bloat** — modern convenience that does not touch original semantics:
  menu, F2 settings, filters, fullscreen (Alt+Enter/F11), gamepad mapping.
- **bug** — a defect in our runtime, fixed to match the original:
  e.g. the PMDB2 board-detection write that silenced TMix music.
- **quirk** — original behavior kept as-is even when it looks odd:
  stage re-entry after clear, original Esc save menu, boot chains
  (Rusty through `BOOT.COM`, TMix through `TM.EXE`).
- **landmine** — model/driver differences that break silently if assumed:
  FM board detection values (0x40 vs 0x41), PIT/GDC clock assumptions,
  scan-code tables. New titles check these first (see `CLAB_INTAKE.md`).

Cheats (Caps Lock / F8 / F12) are bloat-class additions: off by default
unless enabled, and they never change original key meanings.
Runtime magic-number naming inventory: `PC98_RUNTIME_NAMING.md`.

## License

Menu code: MIT (see `LICENSE`), including the original rusty-bin notice
where applicable. Third-party: ymfm BSD-3, SDL3 zlib. The games belong
to their owners.


## Build

`build.bat` (zig c++ cross-compile) or any MSVC/MinGW C++17 compiler:
link `gdiplus`, `gdi32`, `user32`, `kernel32`; subsystem Windows.
XInput is loaded dynamically at runtime.
