@echo off
rem Starts the game from your installed build (Install.cmd builds it). Any arguments go to nintendogs.exe: the game's own window, keys and mouse are
rem described in README.md. The first start needs the ROM unpacked by Install.cmd.
setlocal
rem Double-clicked, the game leaves this window (src/play.cpp, hand_over_from_play_cmd); from a terminal it runs there as before. The quotes of the command line go first: they
rem are doubled for a double-clicked file, which would leave an & in the folder's name outside them.
set "NINTENDOGS_PLAY_CMD="
set "STARTED_AS=%cmdcmdline:"=%"
if not "%STARTED_AS:Play.cmd=%"=="%STARTED_AS%" set "NINTENDOGS_PLAY_CMD=1"
if not exist "%~dp0build\release\nintendogs.exe" (
    echo nintendogs.exe is not built yet: run Install.cmd first.
    if defined NINTENDOGS_PLAY_CMD pause
    exit /b 1
)
"%~dp0build\release\nintendogs.exe" %*
exit /b %errorlevel%
