@echo off
rem Reproduces the first reference set (knowledge/references.json, DESIGN.txt section 6) from the ROM alone: the melonDS frame harness and nintendogs-tool run the same input script,
rem then `compare` aligns and compares every catalogued scene per screen at 256x192. Needs Build.cmd and tools\melonds-frames\Build.cmd to have been run.
rem Usage: tests\first-set.cmd ["path to the .nds"]      Exit code 0: every scene matches (the compare command's).
setlocal
set "ROOT=%~dp0.."
set "ROM=%~1"
if "%ROM%"=="" set "ROM=%ROOT%\Nintendogs - Best Friends\Nintendogs - Best Friends (USA).nds"
set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "HARNESS=%ROOT%\data\local\melonds-frames-build\melonds-frames.exe"
set "OURS=%ROOT%\data\local\compare\first_set"
set "THEIRS=%ROOT%\screenshots\melonds\first_set"
set "SCRIPT=tests/scripts/first_set.txt"

cd /d "%ROOT%" || exit /b 3
"%TOOL%" compare --reference-frames --script %SCRIPT% >nul || exit /b 3
"%HARNESS%" --rom "%ROM%" --script %SCRIPT% --out "%THEIRS%" --hashes --frames @data\local\compare\reference_frames.txt || exit /b 3
if not exist "%OURS%" mkdir "%OURS%"
del /q "%OURS%\*.png" 2>nul
"%TOOL%" run --script %SCRIPT% --frames 9200 --frame-hashes "%OURS%\frames.tsv" --screenshots refs --screenshot-dir "%OURS%" >nul || exit /b 3
"%TOOL%" compare --refs knowledge/references.json --ours "%OURS%" --script %SCRIPT%
exit /b %ERRORLEVEL%
