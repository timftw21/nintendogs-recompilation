@echo off
rem Prepares the game from your own copy: checks your ROM, unpacks it into data\local and records
rem what it contains in knowledge. Later steps (translating and compiling the game) join this
rem script as the recompiler arrives (DESIGN.txt, implementation order).
rem
rem Before running: put your dump of Nintendogs: Best Friends (USA), a .nds file, in the
rem "Nintendogs - Best Friends" folder.
setlocal
cd /d "%~dp0"
set "TOOL=%~dp0build\release\nintendogs-tool.exe"

echo [1/3] Building the tools
call "%~dp0Build.cmd" || goto :failed
"%TOOL%" selftest >nul || goto :failed
echo [2/3] Checking and unpacking your game
"%TOOL%" extract >nul || goto :failed
echo [3/3] Recording what the game contains
"%TOOL%" census >nul || goto :failed

echo.
echo Done. The game itself cannot be built yet: translating its code is the next step.
exit /b 0

:failed
echo.
echo Install stopped. The message above says why; details are in data\local\reports.
exit /b 1
