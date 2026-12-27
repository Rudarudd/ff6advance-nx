# Windows x64 • SNES Advance

This branch adds a local build for Windows 10/11 x64. The desktop host compiled and started on Windows Server 2022. Game testing is still pending. It uses the existing OpenGL renderer. Keep widescreen off for 3D towns.

## First run

1. Use a short writable folder such as `C:\Games\FF6`. Extract the entire [Windows branch ZIP](https://github.com/Rudarudd/ff6advance-nx/archive/refs/heads/windows.zip), or use a Git checkout of this branch.
2. Run **Start-Windows.cmd**. It downloads the compiler pack (about 200 MB) and puts the tools under `%LOCALAPPDATA%\FF6AdvanceBuild`. It uses Git if installed and downloads portable Git if needed. The first playable build also requires an internet connection for Rust and the framework. Allow several GB of free disk space. The scripts leave your system PATH unchanged.
3. Select your own **FFVI SNES Advance v1.8 Regular** `.sfc` or `.smc` file. The unheadered size is 4,194,304 bytes and the expected CRC32 is `5F2A451D`. The full SHA-256 in `rom_identity.txt` is checked before generating code. A 512-byte copier header is accepted. Other releases and additional translation patches will fail this check.
4. Wait for the build to finish. Run the same starter next time. It reuses the player and the remembered ROM path. Drag a different verified file onto the starter to change the path.

Use `Start-Windows.cmd --checkout-only` to prepare the sources without selecting a ROM. The ZIP starter creates a `windows-local` checkout directly in its final location and prints the path. A Git clone uses its working tree directly.

- In a regular local folder, look for `windows-local` beside the starter.
- If you launch from a OneDrive Desktop or folder, new builds go under `%LOCALAPPDATA%\FF6AdvanceBuild\windows-local`. A pre-existing `windows-local` beside the starter takes priority so you keep your saves.
- If the old starter stopped with `[WinError 5]` moving `checkout-...\source`, download the current ZIP and extract it into a fresh folder. Run the new starter normally. It reuses the downloaded tools. Leave older folders intact until you confirm your saves.
- If a fetch is interrupted in the new starter, run it again from the same folder.

The player, saves and settings live in `build-windows` in that tree. Back up `build-windows\saves` before moving the build or replacing a folder. Keep the original ROM file in place. The build never sends your ROM, generated files or saves to GitHub.

## Picture and camera

The first launch uses windowed OpenGL. New Windows settings use English, with `SteadyCamera = on` and `DepthOfField = off` in `build-windows\qol.ini`. Steady mode holds field height at map entry, fixes walking zoom and keeps the battle camera still. Scrolling, vehicle movement and scripted events remain. If a raised path goes out of frame, set `SteadyCamera = off` and restart. To restore the original lens effect change `DepthOfField` to `on`. A pre-existing settings file is preserved.

## Checks and rebuilding

Run these from a command prompt in the folder that contains the starter.

- `Start-Windows.cmd --check` checks the file without building.
- `Start-Windows.cmd --host-only` compiles the desktop host without a ROM. Run it in a clean checkout before generating any C files. This target cannot play the game.
- `Start-Windows.cmd --rebuild` regenerates and recompiles. Add `--no-launch` to stop before starting the player.
- `python windows/test_build.py` runs offline checks from the Git checkout with Python 3.11 or later and Git.

If a step fails, look at the last error in `windows-build.log` beside the starter. Review the log for private paths before sharing excerpts. Never post ROMs, generated source, save states, or game builds. The first Windows test should check launch, 3D town rendering, battle transitions, controller input and save/reload. The original upstream license and third-party notices apply.
