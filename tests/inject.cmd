@echo off
rem The live input test (DESIGN.txt section 14, step 5 phase 1): the window build plays an input script as a person would, with keyboard and mouse events fed through the window's own event
rem loop (nintendogs --inject), in real time, and every screen it reaches is checked against the scripted run's (nintendogs-tool run --script) at the marks of the script.
rem
rem A paced live run is not required to equal the scripted one bit for bit (host to virtual stamping jitters by up to a few milliseconds, and the puppies are seeded from timing). It passes
rem when every press and tap lands: each screen the script is meant to reach is reached, and the dog is bought. Each screenshot is compared whole with the scripted run's frame; where the
rem frame shows random puppies (the 3D view and the portraits of the puppy scenes) and the whole screen differs, only the strips of the interface that hold no puppy count, as in the reference set
rem (the top screen of a puppy scene is then not compared). The stamping jitter and the pacing are in the run's report, data\local\inject-test\<name>\live-report.json.
rem
rem   edges   tests\scripts\live_edges.txt: a one-frame tap, a quick double tap and a drag of the breed list's scrollbar (about 1 minute)
rem   marks   tests\scripts\first_set.txt: the reference set's script, 12 marks, the dog bought and brought home, the save compared (about 3 minutes)
rem
rem The live run uses the default settings (a file that does not exist), not the player's: another internal resolution would change every 3D pixel.
rem Needs Build.cmd and Install.cmd. Usage: tests\inject.cmd [edges] [marks]   (both when no argument is given)
setlocal enabledelayedexpansion
set "ROOT=%~dp0.."
cd /d "%ROOT%"
set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "GAME=%ROOT%\build\release\nintendogs.exe"
set "DIR=%ROOT%\data\local\inject-test"
set "WHAT=%*"
if "%WHAT%"=="" set "WHAT=edges marks"
set FAILED=0

for %%W in (%WHAT%) do (
    if /i "%%W"=="edges" call :one edges tests\scripts\live_edges.txt 3030 "1890 2090 2390 2690 3010" || set FAILED=1
    if /i "%%W"=="marks" call :one marks tests\scripts\first_set.txt 9200 "895 1695 2395 2695 2995 3395 3895 4295 4695 7895 8495 8995" || set FAILED=1
)
if "%FAILED%"=="1" (echo FAILED & exit /b 1)
echo OK: every press and tap landed
exit /b 0

rem :one NAME SCRIPT FRAMES "FRAMES TO SHOOT"
:one
set "NAME=%~1"
set "SCRIPT=%~2"
set "FRAMES=%~3"
set "SHOTS=%~4"
set "RUN=%DIR%\%NAME%"
if exist "%RUN%" rmdir /s /q "%RUN%"
mkdir "%RUN%\live" "%RUN%\scripted" || exit /b 3
set "LIST="
set "RANGES="
for %%S in (%SHOTS%) do (
    if defined LIST (set "LIST=!LIST!,%%S") else (set "LIST=%%S")
    set /a LAST=%%S+4
    if defined RANGES (set "RANGES=!RANGES!,%%S-!LAST!") else (set "RANGES=%%S-!LAST!")
)
echo [%NAME%] the live run: %SCRIPT% through the window as keyboard and mouse events, in real time
"%GAME%" --inject %SCRIPT% --frames %FRAMES% --screenshot-at !LIST! --screenshot-singles --shot-dir "%RUN%\live" --size 512x768 --exit --no-mic --no-save-settings --settings "%RUN%\settings.json" --save-file "%RUN%\live.sav" >nul 2>"%RUN%\live.log" || (type "%RUN%\live.log" & exit /b 1)
copy /y "%ROOT%\data\local\reports\nintendogs.json" "%RUN%\live-report.json" >nul
echo [%NAME%] the scripted run: the same script, headless
"%TOOL%" run --script %SCRIPT% --frames %FRAMES% --screenshots !RANGES! --screenshot-dir "%RUN%\scripted" >nul 2>"%RUN%\scripted.log" || (type "%RUN%\scripted.log" & exit /b 1)
set BAD=0
set CHECKED=0
set MASKED=0
for %%F in ("%RUN%\live\*_bottom.png") do (
    for /f "tokens=4 delims=_" %%A in ("%%~nF") do set "FR=%%A"
    set "FR=!FR:frame=!"
    set "PAD=000000!FR!"
    set "PAD=!PAD:~-6!"
    for %%T in (bottom top) do (
        set "LIVE=%RUN%\live\%%~nF"
        set "LIVE=!LIVE:_bottom=_%%T!.png"
        set "REF=%RUN%\scripted\frame_!PAD!_%%T.png"
        set /a CHECKED+=1
        "%TOOL%" compare "!REF!" "!LIVE!" --out "%RUN%\diff" >nul 2>&1
        if errorlevel 1 (
            rem random puppies (frames from the puppy choice on): the top screen is the puppies and not compared; the bottom screen's header and footer strips are
            if !FR! GEQ 2900 (
                if "%%T"=="top" (
                    set /a MASKED+=1
                ) else (
                    "%TOOL%" compare "!REF!" "!LIVE!" --rect 0,0,256,24 --out "%RUN%\diff" >nul 2>&1 || (echo [%NAME%] frame !FR!: the header of the touch screen differs & set BAD=1)
                    "%TOOL%" compare "!REF!" "!LIVE!" --rect 0,168,256,24 --out "%RUN%\diff" >nul 2>&1 || (echo [%NAME%] frame !FR!: the footer of the touch screen differs & set BAD=1)
                    set /a MASKED+=1
                )
            ) else (
                echo [%NAME%] frame !FR!: the %%T screen differs from the scripted run & set BAD=1
            )
        )
    )
)
if "!BAD!"=="1" exit /b 1
echo [%NAME%] !CHECKED! screens checked against the scripted run, !MASKED! of them only in part (random puppies)
if /i "%NAME%"=="marks" (
    rem the dog is bought: the live run's save holds written data, and it is compared with the scripted run's (equal is expected here, not required)
    powershell -NoProfile -Command "$b=[IO.File]::ReadAllBytes('%RUN%\live.sav'); $n=($b | Where-Object { $_ -ne 255 }).Count; if ($n -lt 1000) { Write-Host \"[marks] the live run's save holds only $n written bytes: no dog was bought\"; exit 1 } else { Write-Host \"[marks] the live run saved the dog: $n written bytes\" }" || exit /b 1
    fc /b "%RUN%\live.sav" "%ROOT%\data\local\run_scratch.sav" >nul 2>&1 && (echo [marks] the live save equals the scripted run's byte for byte) || (echo [marks] the live save differs from the scripted run's)
)
exit /b 0
