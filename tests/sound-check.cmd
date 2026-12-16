@echo off
rem The sound check (DESIGN.txt section 5, step 5 phase 2): our mixer against melonDS 1.1's SPU, sample for sample. Needs Build.cmd, Install.cmd and tools\melonds-frames\Build.cmd (about 2 minutes).
rem
rem   1. The game: the first reference set's first 3,600 frames (the logos, the door, the kennel: music and effects on all but a few channels) are run with `run --sound-log`. Its register writes
rem      and the words its mixer read are replayed through melonDS's SPU (tools\melonds-frames --spu-replay), which has no CPU and no game, and the 10-bit outputs are compared per mixer step.
rem   2. Scenarios the game does not reach: randomised logs of every channel format, loop and one-shot, PSG duty, noise, ADPCM, holds, restarts and both capture units in every mode, recorded by
rem      our mixer on random sample memory. Recorded with melonDS's rules the outputs AND the words melonDS's capture units write must equal ours exactly; recorded with GBATEK's rules the
rem      outputs may differ from melonDS's only where a documented rule differs, and the check says which rule explains how many samples.
setlocal
set "ROOT=%~dp0.."
cd /d "%ROOT%"
set "TOOL=%ROOT%\build\release\nintendogs-tool.exe"
set "MELON=%ROOT%\data\local\melonds-frames-build\melonds-frames.exe"
set "DIR=%ROOT%\data\local\sound"
if not exist "%MELON%" (echo build the harness first: tools\melonds-frames\Build.cmd & exit /b 3)
if not exist "%DIR%" mkdir "%DIR%"

echo [1/3] the game: frames 1-3600 of the first reference set
"%TOOL%" run --script tests\scripts\first_set.txt --frames 3600 --sound-log "%DIR%\game.log" >nul 2>"%DIR%\game-run.log" || (type "%DIR%\game-run.log" & exit /b 1)
"%MELON%" --spu-replay "%DIR%\game.log" --spu-out "%DIR%\game_theirs.bin" 2>"%DIR%\game-theirs.log" || (type "%DIR%\game-theirs.log" & exit /b 1)
"%TOOL%" sound --check --log "%DIR%\game.log" --theirs "%DIR%\game_theirs.bin" >nul 2>"%DIR%\game-check.log" || (type "%DIR%\game-check.log" & echo FAILED & exit /b 1)
type "%DIR%\game-check.log"

echo [2/3] scenarios recorded with melonDS's rules (outputs and capture words must be identical)
for %%S in (1 2 3 4 5 6) do (
    "%TOOL%" sound --scenario 150000 --seed %%S --melonds-rules --log "%DIR%\scn%%S.log" >nul 2>nul || exit /b 1
    "%MELON%" --spu-replay "%DIR%\scn%%S.log" --spu-out "%DIR%\scn%%S_theirs.bin" 2>"%DIR%\scn%%S-theirs.log" || (type "%DIR%\scn%%S-theirs.log" & exit /b 1)
    findstr /c:", 0 different" "%DIR%\scn%%S-theirs.log" >nul || (echo scenario %%S: melonDS's capture words differ from ours & type "%DIR%\scn%%S-theirs.log" & exit /b 1)
    "%TOOL%" sound --check --log "%DIR%\scn%%S.log" --theirs "%DIR%\scn%%S_theirs.bin" >nul 2>"%DIR%\scn%%S-check.log" || (type "%DIR%\scn%%S-check.log" & echo FAILED & exit /b 1)
    echo   seed %%S: identical
)

echo [3/3] scenarios recorded with GBATEK's rules (differences only where a documented rule differs)
for %%S in (1 2 3 4 5 6) do (
    "%TOOL%" sound --scenario 150000 --seed %%S --log "%DIR%\gb%%S.log" >nul 2>nul || exit /b 1
    "%MELON%" --spu-replay "%DIR%\gb%%S.log" --spu-out "%DIR%\gb%%S_theirs.bin" 2>nul || exit /b 1
    "%TOOL%" sound --check --log "%DIR%\gb%%S.log" --theirs "%DIR%\gb%%S_theirs.bin" >nul 2>"%DIR%\gb%%S-check.log" || (type "%DIR%\gb%%S-check.log" & echo FAILED & exit /b 1)
    copy /y "%ROOT%\data\local\reports\sound.json" "%DIR%\gb%%S-report.json" >nul
    powershell -NoProfile -Command "$j=Get-Content '%DIR%\gb%%S-report.json' -Raw | ConvertFrom-Json; $d=$j.differences_left_when_one_rule_follows_melonds; Write-Host ('  seed %%S: GBATEK vs melonDS differ in {0} of {1} steps; left when one rule follows melonDS: capture floor {2}, late busy clear {3}, no hold {4}, no capture modes {5}; all four: {6}; rule events: capture roundings {7}, holds {8}, capture mode steps {9}' -f $j.gbatek_rules_against_melonds_spu.steps_differing, $j.gbatek_rules_against_melonds_spu.steps_compared, $d.capture_floor, $d.late_busy_clear, $d.no_hold, $d.no_capture_modes, $j.melonds_rules_against_melonds_spu.steps_differing, $j.rule_events.capture_samples_rounded_differently, $j.rule_events.one_shot_ends_with_hold, $j.rule_events.capture_steps_with_addition_or_channel_source)"
)
echo OK
exit /b 0
