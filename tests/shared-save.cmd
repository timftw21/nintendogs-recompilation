@echo off
rem One save in both emulators (DESIGN.txt section 6; the step 4 open item "the dog is checked only against our own reference"): a backup image that holds a dog is made by playing
rem tests\scripts\first_set.txt headless (the Dachshund bought and brought home), then nintendogs-tool and the melonDS frame harness both start from it, with the same RTC, and play
rem tests\scripts\home_from_save.txt (the title, the home dialogs, the Home menu). `compare` checks the shared-save scenes of knowledge/references.json: the touch screen, with the dog's
rem portrait, must be identical; the top screen's 3D dog is masked (its movements come from a random seed that differs between the emulators: see the masks' reasons).
rem Needs Build.cmd and tools\melonds-frames\Build.cmd. Usage: tests\shared-save.cmd ["path to the .nds"]      Exit code 0: every scene matches (the compare command's).
setlocal
set "ROOT=%~dp0.."
set "ROM=%~1"
if "%ROM%"=="" set "ROM=%ROOT%\Nintendogs - Best Friends\Nintendogs - Best Friends (USA).nds"
set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "HARNESS=%ROOT%\data\local\melonds-frames-build\melonds-frames.exe"
set "DIR=%ROOT%\data\local\shared-save"
set "OURS=%ROOT%\data\local\compare\shared_save"
set "THEIRS=%ROOT%\screenshots\melonds\shared_save"
set "SCRIPT=tests/scripts/home_from_save.txt"
set "RTC=2000-01-01T00:10:00"

cd /d "%ROOT%" || exit /b 3
if not exist "%DIR%" mkdir "%DIR%"
echo [1/4] the save: first_set.txt played headless
"%TOOL%" run --script tests/scripts/first_set.txt --frames 9200 >nul 2>"%DIR%\make.log" || (type "%DIR%\make.log" & exit /b 3)
copy /y "%ROOT%\data\local\run_scratch.sav" "%DIR%\dog.sav" >nul || exit /b 3
echo [2/4] melonDS from the save
"%TOOL%" compare --reference-frames --script %SCRIPT% >nul || exit /b 3
"%HARNESS%" --rom "%ROM%" --script %SCRIPT% --save "%DIR%\dog.sav" --rtc %RTC% --out "%THEIRS%" --hashes --frames @data\local\compare\reference_frames.txt >"%DIR%\theirs.log" 2>&1 || (type "%DIR%\theirs.log" & exit /b 3)
echo [3/4] nintendogs-tool from the save
if not exist "%OURS%" mkdir "%OURS%"
del /q "%OURS%\*.png" 2>nul
"%TOOL%" run --script %SCRIPT% --save "%DIR%\dog.sav" --rtc %RTC% --frames 2700 --frame-hashes "%OURS%\frames.tsv" --screenshots refs --screenshot-dir "%OURS%" >nul 2>"%DIR%\ours.log" || (type "%DIR%\ours.log" & exit /b 3)
echo [4/4] compare
"%TOOL%" compare --refs knowledge/references.json --ours "%OURS%" --script %SCRIPT%
exit /b %ERRORLEVEL%
