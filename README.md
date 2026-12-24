# BrowserDownloadsView

Tool for manual SS checks in FiveM and other games: shows every file downloaded in **Chrome, Edge, Brave, Opera GX and Firefox**, for every profile and every Windows user on the PC.

Written from scratch: own SQLite file reader, own UI (Direct2D), no third-party libraries.

## Features
- All profiles (Default, Profile N, Opera GX side profiles, Chrome snapshots, Firefox profiles) and all users (runs as administrator)
- Reads the history while the browser is open
- **Zone.Identifier**: files in Downloads / Desktop that Windows marked as downloaded but that are no longer in any browser history (history wiped)
- Recovers deleted download rows when the database still has them
- Status of each file (On disk / Deleted)
- Filters: Executables, Archives, Deleted, On disk, No history, Since logon + search
- Tooltips: full path, URL chain, referrer, danger type
- Right-click: copy name / path / URL / web page, open file location. Right-click a header to hide columns

## Keys
F5 refresh, Ctrl+F search, Ctrl+C copy path, Enter or double-click open location.

## Build
- Linux (mingw-w64): `./build.sh`
- Visual Studio 2022: `build.bat` from "x64 Native Tools Command Prompt"

Runs on Windows 10 and 11.

made by Nors
