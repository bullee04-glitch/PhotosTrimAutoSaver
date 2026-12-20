# PhotosTrimAutoSaver

Trim videos in Windows Photos fast and easy.
1. run the exe
2. use "movies and tv / photos app" to trim videos (windows program)
3. trimmed videos automatically save to the source video folder
4. Ctrl + V anywhere. no manually selecting it

**Why it exists:** Photos' trim workflow makes you do the boring parts by hand -
the Save As dialog starts in the wrong folder, the trim window hides behind
other windows, nothing tells you how big the trimmed clip will be, and when
rendering is done you have to find the file and copy it yourself.
PhotosTrimAutoSaver does those steps for you, so trimming becomes:
drag, Save as copy, paste.

## Resources

- **RAM:** ~3 MB private memory, ~1 MB working set when idle.
- **Disk:** a single ~270 KB exe - static CRT, no dependencies, no .NET runtime.
- **CPU:** ~0% when idle; overlay work is throttled so an open viewer window costs only ~30 ms CPU per 10 seconds.
- **Log:** rotates at 2 MB (`log.txt` → `log.txt.old`).
- **Display:** DPI-aware (per-monitor), safe across multi-monitor setups.
- **Language:** user-facing text follows the Windows display language (English and Norwegian included, English fallback for others). Numbers use your regional decimal separator.
- **Platform:** Windows 10/11 with the Microsoft Photos app. Optional: `ffprobe` (on PATH or from the WinGet ffmpeg package) for the most accurate size estimate.

## Usage

Just trim. Nothing to configure:

1. Open a video in Photos or Media Player and click **Trim**.
2. The Photos window comes to the front by itself.
3. Drag the trim handles - the green overlay updates the estimated size live, e.g. `Trimmed: approx. 37.9–40.3 MB | 0:35 (100%)`. While the first estimate is being calculated it shows `Trimmed: calculating …`.
4. Click **Save as copy**. The Save As dialog is filled with the source video's folder and Photos' suggested name, and saved for you.
5. When rendering finishes, the file is copied to the clipboard - press Ctrl+V wherever you want it.

If a file with that name already exists, the normal overwrite confirmation is left for you to answer. Cancelling it copies nothing.

## Controls

- Runs fully hidden: no tray icon, no windows.
- **Pause:** create an empty file named `paused` in `%LOCALAPPDATA%\PhotosTrimAutoSaver\` - remove it to resume.
- **Stop:** `schtasks /end /tn PhotosTrimAutoSaver`, or kill it in Task Manager.
- **Log:** `%LOCALAPPDATA%\PhotosTrimAutoSaver\log.txt`
- **Uninstall:** `schtasks /delete /tn PhotosTrimAutoSaver /f` and delete `%LOCALAPPDATA%\PhotosTrimAutoSaver`.

## How it works

- Native Win32 background helper (C++), no .NET runtime.
- Watches for Photos' Save As dialog (`#32770`, owned by Photos) and automates it.
- Reads the trim sliders through UI Automation (`LeftTrimSlider` / `RightTrimSlider`).
- Estimates the trimmed size from the source's real packet sizes: `ffprobe` builds a per-bucket bitrate profile in a background thread, so the estimate for any trim range is the exact source bytes of that range (VBR-safe, real audio bitrate) instead of an average-bitrate guess.
- Shows a size range instead of one number, calibrated from actually saved files (per source video when available), because Photos' re-encode can land a few percent above or below the source bytes.
- Single-instance mutex; a logon task restarts it automatically if it crashes.

## What it does

- **Auto-saves next to the source:** a trimmed copy lands in the original video's folder with Photos' suggested name (`<video> - Trim.mp4`).
- **Brings the trim window to the front** when it opens.
- **Live trim size overlay:** a green, click-through overlay shows the estimated trimmed size while you drag the handles.
- **Clipboard-ready result:** the finished file is copied to the clipboard exactly like Ctrl+C in Explorer, ready for Ctrl+V anywhere.
- **Stays out of the way:** overwrite prompts are left to you, and it runs silently in the background.

## Install

Download `PhotosTrimAutoSaver.exe` from the latest release and run it. That's it:

- It installs itself to `%LOCALAPPDATA%\PhotosTrimAutoSaver\` and registers a logon task,
  so it is already running after every reboot (install and forget).
- A small **Done.** window confirms it, then closes itself after a few seconds.
- If Microsoft Photos is missing, it installs it automatically with winget while a
  progress bar runs, then opens the Default apps page so you can make Photos the
  default app for videos (Windows does not allow apps to change that themselves).
- At logon it runs silently (`--silent`), so no window appears on every login.

### Windows security warning

The exe is not code-signed yet, so Windows may show "The publisher could not be verified"
the first time you run it (that is the Mark-of-the-Web warning, not a virus alert).
Click **Run**, or unblock it first:

```powershell
Unblock-File .\PhotosTrimAutoSaver.exe
```

(or right-click the file -> Properties -> Unblock). Once it is signed, this warning goes away.

### Build from source

Visual Studio 2022 Build Tools (MSVC x64) required:

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cl /nologo /O1 /GL /Gy /Gw /MT /EHsc /std:c++17 /W4 /DUNICODE /D_UNICODE PhotosTrimAutoSaver.cpp /Fe:PhotosTrimAutoSaver.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF
```

`/MANIFEST:EMBED` embeds the Common Controls v6 manifest (themed controls and marquee progress bar).

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

See [SIGNING.md](SIGNING.md) for team roles and the privacy policy.