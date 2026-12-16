@echo off
rem Starts the game from your installed build (Install.cmd builds it). Any arguments go to nintendogs.exe: the game's own window, keys and mouse are
rem described in README.md. The first start needs the ROM unpacked by Install.cmd.
setlocal
cd /d "%~dp0"
if not exist "%~dp0build\release\nintendogs.exe" (
    echo nintendogs.exe is not built yet: run Install.cmd first.
    exit /b 1
)
"%~dp0build\release\nintendogs.exe" %*
exit /b %errorlevel%
