# PhotosTrimAutoSaver

Trim videos in Windows Photos without ever touching the Save As dialog.

## Resources

- **RAM:** ~3 MB private memory, ~1 MB working set when idle.
- **Disk:** a single ~240 KB exe - static CRT, no dependencies, no .NET runtime.
- **CPU:** ~0% when idle; overlay work is throttled so an open viewer window costs only ~30 ms CPU per 10 seconds.
- **Log:** rotates at 2 MB (`log.txt` → `log.txt.old`).
- **Display:** DPI-aware (per-monitor), safe across multi-monitor setups.
- **Platform:** Windows 10/11 with the Microsoft Photos app. Optional: `ffprobe` (on PATH or from the WinGet ffmpeg package) for the most accurate size estimate.

## Usage

Just trim. Nothing to configure:

1. Open a video in Photos or Media Player and click **Trim**.
2. The Photos window comes to the front by itself.
3. Drag the trim handles - the green overlay updates the estimated size live, e.g. `Trimmed: approx. 10,8 MB | 0:12 (30%)`.
4. Click **Save as copy**. The Save As dialog is filled with the source video's folder and Photos' suggested name, and saved for you.
5. When rendering finishes, the file is copied to the clipboard - press Ctrl+V wherever you want it.

If a file with that name already exists, the normal overwrite confirmation is left for you to answer. Cancelling it copies nothing.

## Controls

- Runs fully hidden: no tray icon, no windows.
- **Pause:** create an empty file named `paused` in `%LOCALAPPDATA%\PhotosTrimAutoSaver\` - remove it to resume.
- **Stop:** `schtasks /end /tn PhotosTrimAutoSaver`, or kill it in Task Manager.
- **Log:** `%LOCALAPPDATA%\PhotosTrimAutoSaver\log.txt`
- **Uninstall:** `schtasks /delete /tn PhotosTrimAutoSaver /f` and delete the program folder.

## How it works

- Native Win32 background helper (C++), no .NET runtime.
- Watches for Photos' Save As dialog (`#32770`, owned by Photos) and automates it.
- Reads the trim sliders through UI Automation (`LeftTrimSlider` / `RightTrimSlider`).
- Estimates the trimmed size from the source bitrate, probed with `ffprobe` in a background thread.
- Single-instance mutex; a logon task restarts it automatically if it crashes.

## What it does

- **Auto-saves next to the source:** a trimmed copy lands in the original video's folder with Photos' suggested name (`<video> - Trim.mp4`).
- **Brings the trim window to the front** when it opens.
- **Live trim size overlay:** a green, click-through overlay shows the estimated trimmed size while you drag the handles.
- **Clipboard-ready result:** the finished file is copied to the clipboard exactly like Ctrl+C in Explorer, ready for Ctrl+V anywhere.
- **Stays out of the way:** overwrite prompts are left to you, and it runs silently in the background.

## Install

1. Download the latest release zip (`PhotosTrimAutoSaver.zip`) and extract it anywhere (e.g. `C:\Tools\PhotosTrimAutoSaver`).
2. Run `install.bat` - it registers the logon task and starts the helper.

Or register the task manually:

```bat
schtasks /create /tn PhotosTrimAutoSaver /tr "\"C:\Tools\PhotosTrimAutoSaver\PhotosTrimAutoSaver.exe\"" /sc onlogon /rl limited
schtasks /run /tn PhotosTrimAutoSaver
```

That's it - from then on it starts with Windows and runs hidden.

### Build from source

Visual Studio 2022 Build Tools (MSVC x64) required:

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cl /nologo /O1 /GL /Gy /Gw /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE PhotosTrimAutoSaver.cpp /Fe:PhotosTrimAutoSaver.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF
```
