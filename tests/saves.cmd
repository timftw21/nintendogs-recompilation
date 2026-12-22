@echo off
rem The saves test (DESIGN.txt section 3, step 5 phase 1): the window build plays the first reference set's script (the puppy is bought and brought home), the game saves, and a second
rem start from that .sav shows the same dog at home. Needs Build.cmd and Install.cmd. About a minute.
rem
rem   1. nintendogs --script first_set.txt: buys the puppy; the game writes a backup flash image, which the save writer puts in data\local\saves-test\first.sav atomically.
rem   2. The file must be a raw 256 KiB image that is not blank.
rem   3. nintendogs --script home_from_save.txt --save-file that .sav: the game starts from it, shows the title, the puppy at home and the Home menu.
rem   4. The dog's portrait on the Home menu in the first run (frame 9150) and the second (frame 2800) must match pixel for pixel inside its frame.
rem   5. A save that cannot be written: the writer thread logs it, retries, and the report (and the window's title bar) says so; the next good write clears it (a selftest checks that).
rem Screenshots of both runs are in data\local\saves-test\run1 and run2 (256x192 PNGs per screen).
setlocal
set "ROOT=%~dp0.."
cd /d "%ROOT%"
set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "GAME=%ROOT%\build\release\nintendogs.exe"
set "DIR=%ROOT%\data\local\saves-test"
if exist "%DIR%" rmdir /s /q "%DIR%"
mkdir "%DIR%" || exit /b 3

echo [1/4] first start: buying the puppy and bringing it home (about 50 s)
"%GAME%" --script tests\scripts\first_set.txt --frames 9200 --save-file "%DIR%\first.sav" --screens 9150 --shot-dir "%DIR%\run1" --exit --no-save-settings >nul 2>"%DIR%\run1.log" || (type "%DIR%\run1.log" & exit /b 1)

echo [2/4] the save file
for %%F in ("%DIR%\first.sav") do set "SIZE=%%~zF"
if not "%SIZE%"=="262144" (echo first.sav is %SIZE% bytes, not 262144 & exit /b 1)
rem A blank chip is all FFh: the file must have written bytes in it.
powershell -NoProfile -Command "$b=[IO.File]::ReadAllBytes('%DIR%\first.sav'); $n=($b | Where-Object { $_ -ne 255 }).Count; if ($n -lt 1000) { Write-Host \"first.sav holds only $n written bytes\"; exit 1 } else { Write-Host \"first.sav: 262144 bytes, $n written\" }" || exit /b 1

echo [3/4] second start from that save (about 10 s)
copy /y "%DIR%\first.sav" "%DIR%\second.sav" >nul
"%GAME%" --script tests\scripts\home_from_save.txt --frames 2800 --save-file "%DIR%\second.sav" --screens 300,2800 --shot-dir "%DIR%\run2" --exit --no-save-settings >nul 2>"%DIR%\run2.log" || (type "%DIR%\run2.log" & exit /b 1)

echo [4/4] the dog on the Home menu of both runs
"%TOOL%" compare "%DIR%\run1\frame_009150_bottom.png" "%DIR%\run2\frame_002800_bottom.png" --rect 186,127,38,38 --out "%DIR%\portrait" >"%DIR%\portrait.json" || (type "%DIR%\portrait.json" & echo the dog's portrait differs & exit /b 1)
rem The control: the same check against a frame that is not the Home menu (the title screen of the second run) must fail, so that the check can.
"%TOOL%" compare "%DIR%\run1\frame_009150_bottom.png" "%DIR%\run2\frame_000300_bottom.png" --rect 186,127,38,38 --out "%DIR%\control" >"%DIR%\control.json" && (echo the control passed, so the portrait check proves nothing & exit /b 1)
echo [5/5] a save that cannot be written reaches the player (a read-only blank .sav; the window build keeps trying and reports it)
powershell -NoProfile -Command "[IO.File]::WriteAllBytes('%DIR%\blocked.sav', (,[byte]255 * 262144))"
attrib +R "%DIR%\blocked.sav"
"%GAME%" --script tests\scripts\first_set.txt --frames 5200 --save-file "%DIR%\blocked.sav" --exit --no-save-settings >nul 2>"%DIR%\blocked.log"
rem 3: the game ended with its last save not written.
if not "%ERRORLEVEL%"=="3" (type "%DIR%\blocked.log" & echo the game's exit code does not say that the last save was not written & exit /b 1)
powershell -NoProfile -Command "$j=Get-Content '%ROOT%\data\local\reports\nintendogs.json' -Raw | ConvertFrom-Json; if ($j.save.failures -ge 1 -and $j.save.failing_at_exit -and $j.save.last_error -like '*blocked.sav*') { Write-Host \"the failure was reported: $($j.save.failures) failed writes, '$($j.save.last_error)'\" } else { Write-Host 'the failed save was not reported'; exit 1 }" || exit /b 1
findstr /c:"NOT written" "%DIR%\blocked.log" >nul || (echo the writer thread did not log the failure & exit /b 1)
attrib -R "%DIR%\blocked.sav"
if not exist "%DIR%\blocked.unsaved.sav" (echo the save that could not be written was not kept beside the file & exit /b 1)
echo OK: the second start shows the same dog at home (the portrait matches; the same check on the title screen fails, as it must).
exit /b 0
