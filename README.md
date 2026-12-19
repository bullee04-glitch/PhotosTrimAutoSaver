PhotosTrimAutoSaver
==================

Trim videos in Windows Photos without touching the Save As dialog.

**One click. "Lagre som kopi" → done.** The trimmed file lands next to the
original video with Photos' own suggested name (`<video> - Trim.mp4`), the
Photos window pops to the front by itself, a green overlay shows the live
estimated trim size while you drag the sliders, and when rendering finishes the
finished file is on your clipboard - Ctrl+V anywhere.

---

What it does
------------

When you trim a video in the Windows Photos app and click **Save as copy**
(Photos opens the Windows "Save As" picker dialog), this little background tool:

1. **Fills in the source folder** - the dialog points to the video's own folder
   and clicks **Save** for you. The file keeps whatever name Photos suggests
   (`<video> - Trim.mp4`). No folder picking, every time, every folder.
2. **Brings the trim window to the front** automatically when it opens (e.g.
   when you click "Trim" in Media Player) - no taskbar clicking.
3. **Live trim size overlay** - while the trim editor is open, a green,
   click-through overlay in the Photos window shows the estimated size of the
   trimmed output, updating live as you drag the trim sliders, e.g.
   `Trimmet: ca. 10,8 MB | 0:12 (30%)`. Based on the source video's bitrate
   (Photos preserves it when trimming) times the trimmed duration - typically
   accurate within a few percent. Estimate, not exact final size.
4. **Clipboard-ready result** - when rendering is actually finished, the file is
   copied to the clipboard exactly like Ctrl+C in Explorer, so you can paste it
   anywhere with Ctrl+V right away (Explorer, Discord, chat, email...).
   Cancel the overwrite prompt for an existing `- Trim.mp4`? Nothing is copied.

If a file with that name already exists, Windows' normal overwrite confirmation
pops up and is left for you to answer (Yes/No).

How it works
------------

- Tray-free, window-free Win32 background helper (native C++, no .NET runtime).
- Watches for Photos' Save As dialog (`#32770`, owned by Photos) and automates it.
- Reads the trim sliders via UI Automation (`LeftTrimSlider` / `RightTrimSlider`).
- Estimates with `ffprobe` bitrate probing in a background thread.
- Single-instance, self-healing: auto-starts at logon via Task Scheduler and
  restarts automatically if it crashes.

Install
-------

1. Download the latest release zip (`PhotosTrimAutoSaver.zip`) and extract it
   anywhere (e.g. `C:\Tools\PhotosTrimAutoSaver`).
2. Run `install.bat` (or register the task yourself):

   ```bat
   schtasks /create /tn PhotosTrimAutoSaver /tr "C:\Tools\PhotosTrimAutoSaver\PhotosTrimAutoSaver.exe" /sc onlogon /rl limited
   ```

3. Log off/on (or run `schtasks /run /tn PhotosTrimAutoSaver`).

Requirements: Windows 10/11, the Microsoft Photos app. `ffprobe` is optional -
the tool finds it on PATH or in the WinGet ffmpeg package; without it the size
overlay falls back to file-size/duration estimates.

Usage
-----

Just trim. Nothing to configure:

1. Open a video in Photos / Media Player → **Trim** (or Edit > Trim).
2. The Photos window comes to the front by itself.
3. Drag the trim handles - the green overlay updates the estimated size live.
4. Click **Save as copy**. The Save As dialog auto-fills the source folder and
   saves with Photos' suggested name.
5. When rendering finishes, the file is copied to the clipboard - Ctrl+V
   wherever you want it.

Controls
--------

- Runs fully hidden: no tray icon, no windows.
- **Pause:** create an empty file named `paused` in
  `%LOCALAPPDATA%\PhotosTrimAutoSaver\` - remove it to resume.
- **Stop:** `schtasks /end /tn PhotosTrimAutoSaver`, or kill it in Task Manager.
- **Log:** `%LOCALAPPDATA%\PhotosTrimAutoSaver\log.txt`
- **Uninstall:** `schtasks /delete /tn PhotosTrimAutoSaver /f` and delete the
  program folder.

Build from source
-----------------

Visual Studio 2022 Build Tools (MSVC x64) required:

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cl /nologo /O1 /GL /Gy /Gw /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE PhotosTrimAutoSaver.cpp /Fe:PhotosTrimAutoSaver.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF
```

Resources
---------

- Private RAM: ~3 MB idle. Exe: ~240 KB static CRT, no dependencies.
- Log rotation at 2 MB (`log.txt` → `log.txt.old`).
- DPI-aware (per-monitor), multi-monitor safe.
