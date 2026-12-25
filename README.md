# NFSCa Cabinet Menu

An optional component for [NFSCa Jailbreak](https://github.com/nlgxzef/NFSCaJailbreak). It runs the original menu of the **Need for Speed: Carbon Arcade** cabinet on a normal PC, where you pick the track, car, customization and transmission, then starts the game with your choices.

On the cabinet this menu is a separate program (Global VR's GvrShell), which needs the cabinet's I/O board, card reader and database. This component is a small DLL that takes their place.

## AI Notice
- This component is created with the assistance of Claude Code.

## Requirements

- Need for Speed: Carbon Arcade with NFSCa Jailbreak
- The arcade version's [v1.0 install CDs](https://archive.org/download/need-for-speed-carbon-v-1.0-pn-050-0151-01-june-16-2008), for the menu's own files. They are not included here.
- [Python 3](https://www.python.org/downloads/), to take those files out of the CDs

## Installation

1. Make a folder named `CabinetMenu` in the game folder.
2. Copy the contents of all 5 CDs into one folder.
3. Take the menu's files out of them. This needs about 500 MB:
   ```
   python ExtractCDs.py --menu "<folder with the CD files>" "<game folder>\CabinetMenu"
   ```
4. Copy `CabinetMenu.ini` and the two `Start Menu` files into `CabinetMenu`, and `version.dll` into `CabinetMenu\bin`:
   ```text
   <game folder>
   ├── CarbonRelease.exe
   └── CabinetMenu
       ├── Audio
       ├── Textures
       ├── Video
       ├── bin
       │   ├── AMPlayer.exe
       │   ├── version.dll
       │   └── ...
       ├── CARBON_Attract.am
       ├── ...
       ├── CabinetMenu.ini
       ├── Start Menu.bat
       └── Start Menu (Windowed).bat
   ```
5. Run `Start Menu.bat` for full screen or `Start Menu (Windowed).bat` for a 1280x720 window.

The menu folder can be anywhere else too. Set `Folder` in `CabinetMenu.ini` to the game folder then.

## Controls

| Keyboard | Controller | Cabinet button |
|---|---|---|
| Left / Right | Left stick, D-pad | Wheel: move the selection |
| Up | RT | Gas: select |
| Down | LT | Brake |
| Enter or S | A or Start | Start: select |
| V | Y | View |
| L or Backspace | B | Look back |
| M | X | Music |
| N | RB | NOS |
| E or Space | LB | E-brake |
| Esc | | Close the menu |

## Settings

`CabinetMenu.ini` has the game folder and exe, resolution, extra command line options, MPH, force feedback and music volume. The game uses NFSCa Jailbreak's video settings unless a resolution is set there.

## Known limits

- Career, high scores, ghosts, linked cabinets and the operator menu are not available.
- Full screen shows the menu in 16:9 and up to 2048 pixels wide, with black around it. The menu's player doesn't load in wider windows.

## How it works

`AMPlayer.exe` loads the DLL as `version.dll`. The DLL gives the menu's scripts the functions they expect from the cabinet, and keeps the player's registry values in memory instead of writing them. It only lets the player start the exe set in `CabinetMenu.ini`. `CabinetMenu.log` shows what it did, including the game's command line.

## Extracting all of the CDs

Without `--menu`, `ExtractCDs.py` extracts every file in the installer (about 4.1 GB), including the v1.0 game and the cabinet's own programs:
```
python ExtractCDs.py "<folder with the CD files>" "<output folder>"
```

## Building

Open `NFSCaCabinetMenu.sln` in Visual Studio 2022 and build `Release | Win32`. The result is `Release\version.dll`.
