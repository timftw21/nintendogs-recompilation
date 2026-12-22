@echo off
rem Bark Mode with nobody in range, and "Power off now?" (DESIGN.txt section 3, the wireless and power management parts), by playing tests\scripts\bark_mode.txt headless: two searches for a
rem partner in one session, the lid closed and opened during the first; the Home menu is back after each; then the game saves and turns the console off, which ends the run.
rem Needs Build.cmd and a save of your own: 262,144 bytes, with a puppy that has learned its name (the Home menu has no Go Out before that, and no script of the repository teaches a name yet).
rem The save is read, never written. The puppy has to be awake and well: the clock is set to an afternoon (second argument, default 2005-10-05T14:00:00), and one earlier than the save's own
rem counts as no time passed. Usage: tests\bark-mode.cmd <file.sav> [YYYY-MM-DDTHH:MM:SS]
rem Exit code 0: all of it happened. The screens are in data\local\bark-mode (256x192 PNGs).
setlocal
set "ROOT=%~dp0.."
set "SAVE=%~f1"
set "RTC=%~2"
if "%RTC%"=="" set "RTC=2005-10-05T14:00:00"
if "%~1"=="" (echo usage: tests\bark-mode.cmd ^<file.sav^> [YYYY-MM-DDTHH:MM:SS] & exit /b 2)
if not exist "%SAVE%" (echo %SAVE% does not exist & exit /b 2)
cd /d "%ROOT%" || exit /b 3
if "%TOOL%"=="" set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "DIR=%ROOT%\data\local\bark-mode"
if not exist "%DIR%" mkdir "%DIR%"
del /q "%DIR%\*.png" 2>nul

echo [1/3] playing the script (about 20 s)
"%TOOL%" run --script tests\scripts\bark_mode.txt --save "%SAVE%" --rtc %RTC% --frames 8000 --screenshots 950,2500,2900,3300,3950,5690,6300 --screenshot-dir "%DIR%" >"%DIR%\run.json" 2>"%DIR%\run.log"
findstr /c:"\"outcome\": \"powered_off\"" "%DIR%\run.json" >nul || (type "%DIR%\run.log" & echo the run did not end with the console turned off & exit /b 1)

echo [2/3] the searches: the same screen before the lid was closed, after it was opened, and the second time
"%TOOL%" compare "%DIR%\frame_002500_bottom.png" "%DIR%\frame_003300_bottom.png" --out "%DIR%\lid" >nul 2>&1 || (echo the search screen changed over the closed lid & exit /b 1)
"%TOOL%" compare "%DIR%\frame_002500_bottom.png" "%DIR%\frame_005690_bottom.png" --out "%DIR%\again" >nul 2>&1 || (echo the second search differs from the first & exit /b 1)
findstr /r /c:"\"wifi_frames_sent\": [1-9][0-9][0-9]" "%DIR%\run.json" >nul || (echo the wireless hardware sent nothing: there was no search & exit /b 1)
rem The control: the search screen is not the Home menu.
"%TOOL%" compare "%DIR%\frame_002500_bottom.png" "%DIR%\frame_000950_bottom.png" --out "%DIR%\control" >nul 2>&1 && (echo the control passed, so the comparisons prove nothing & exit /b 1)

echo [3/3] the Home menu after each search
"%TOOL%" compare "%DIR%\frame_000950_bottom.png" "%DIR%\frame_003950_bottom.png" --rect 0,0,256,140 --out "%DIR%\home" >nul 2>&1 || (echo the first search did not end on the Home menu & exit /b 1)
"%TOOL%" compare "%DIR%\frame_000950_bottom.png" "%DIR%\frame_006300_bottom.png" --rect 0,0,256,140 --out "%DIR%\home" >nul 2>&1 || (echo the second search did not end on the Home menu & exit /b 1)
echo Bark Mode searches, survives the lid and ends; the console turns off.
exit /b 0
