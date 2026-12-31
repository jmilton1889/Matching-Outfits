# Matching Outfits

A story-mode mod for GTA VI on PC. Change into a saved outfit, and if Jason or Lucia is with you, they change into **their** saved
outfit of the same name. It works both ways, from a wardrobe or a car's trunk.

## You need

- GTA VI build **1.0.2.1** on a PC runner, offline story mode. Tested on Tequila. Other runners are untested
- **VISE** (tested with 1.2.0) or **ViceHook** (0.27 or newer advised, not tested in game)
- Optional: **Kerosene** 0.10 or newer, for the in-game menu page

## Install

1. Close the game.
2. Copy `MatchingOutfits.asi` into `plugins` (VISE) or `mods` (ViceHook alone). With Kerosene, use the folder that holds `Kerosene.asi`.
3. Start the game, load your save, and wait about 30 seconds.
4. Press **F4 > Addons > Matching Outfits** and switch on **Match My Partner's Outfit**. Without Kerosene, set `Enabled=1` in
   `MatchingOutfits.ini`, which the mod makes beside itself on the first start.

To update, replace the `.asi`. To remove, delete the three `MatchingOutfits` files (`.asi`, `.ini`, `.log`).

## Use

1. Save an outfit as Jason and one as Lucia, both with the same name.
2. With the other lead nearby, change into yours. They change a second or two later, or once they come near.

| Menu row | What it does |
|---|---|
| Match My Partner's Outfit | The main switch. Starts off |
| Show Messages | Messages when your partner changes, or has no outfit of that name. Starts on |
| Saved Outfit Worn | The slot number each lead has on. 0: not a saved outfit |
| Match Now | Matches your partner once, even with the switch off |
| Give Back Their Clothes | Puts your partner back in what they wore before the first match |
| Reload Settings | Reads the `.ini` again |

`MatchingOutfits.ini` also sets the distance (30 m) and whether to pause during missions (yes). To match outfits with **different**
names, add their slot numbers under `[Pairs]`, Jason's first, such as `8=2`. `MatchingOutfits.log` lists the slot numbers.

## If nothing changes

Your partner keeps their clothes when they have no outfit of that name, are too far away, or a mission or cutscene is running. For
anything else, look in `MatchingOutfits.log`, and include it when you report a problem. It holds your outfit names, but no user name
or folder path.

The match isn't saved: the game can put your partner back in their own clothes, for example after loading.

## Build

With Visual Studio 2022 (**Desktop development with C++**), run `build.bat`. The result is `build\Release\MatchingOutfits.asi`.

Or with [Zig](https://ziglang.org), on Windows or Linux, as one line. The included `.asi` was made this way:

```
zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -static -s -shared -DNOMINMAX -DWIN32_LEAN_AND_MEAN -Ithird_party/vicehook-0.27.0/inc -Ithird_party/kerosene-addon-1.3 src/plugin.cpp third_party/vicehook-0.27.0/lib/ViceHook.lib -o MatchingOutfits.asi
```

All of the mod's code is in `src/plugin.cpp`.

## Licence

MIT, see `LICENSE`. Third-party code and credits: `THIRD-PARTY.md`. An unofficial fan project, not affiliated with Rockstar Games or
Take-Two Interactive. It includes no game files.
