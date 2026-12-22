@echo off
rem Prepares the game from your own copy: checks your ROM, unpacks it into data\local, records what it contains in knowledge, translates the game's code to C++ and builds the game.
rem Play.cmd starts it afterwards. The translation and the second build take several minutes (the game is about 120 source files of generated code).
rem
rem Before running: put your dump of Nintendogs: Best Friends (USA), a .nds file, in the
rem "Nintendogs - Best Friends" folder.
setlocal
cd /d "%~dp0"
set "TOOL=%~dp0build\release\nintendogs-tool.exe"

echo [1/5] Building the tools
call "%~dp0Build.cmd" || goto :failed
"%TOOL%" selftest >nul || goto :failed
echo [2/5] Checking and unpacking your game
"%TOOL%" extract >nul || goto :failed
echo [3/5] Recording what the game contains
"%TOOL%" census >nul || goto :failed
echo [4/5] Translating the game (several minutes)
"%TOOL%" recompile --stage generate >nul || goto :failed
echo [5/5] Building the game from the translated code (several minutes)
call "%~dp0Build.cmd" || goto :failed
"%TOOL%" selftest >nul || goto :failed

echo.
echo Done. Run Play.cmd to play.
exit /b 0

:failed
echo.
echo Install stopped. The message above says why; details are in data\local\reports.
exit /b 1
