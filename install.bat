@echo off
REM PhotosTrimAutoSaver - install helper
REM Registers the scheduled task that starts the helper at logon.
REM Run as a normal user (no admin needed).

set "EXE=%~dp0PhotosTrimAutoSaver.exe"
if not exist "%EXE%" (
    echo PhotosTrimAutoSaver.exe not found next to install.bat.
    exit /b 1
)

schtasks /create /tn PhotosTrimAutoSaver /tr "\"%EXE%\"" /sc onlogon /rl limited /f >nul
echo Task registered. Starting helper...
schtasks /run /tn PhotosTrimAutoSaver >nul
echo Done. PhotosTrimAutoSaver is running in the background.
echo Pause: create "paused" in %%LOCALAPPDATA%%\PhotosTrimAutoSaver\
echo Stop:  schtasks /end /tn PhotosTrimAutoSaver