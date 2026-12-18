@echo off
setlocal
cd /d "%~dp0"
set "viewer=out\vs\bin\Release\scene_viewer.exe"
set "args=--width 1920 --height 1080 --start-scene-index 4"
set "GI1_VALIDATE_BRICKS="
if /i "%~1"=="benchmark" goto benchmark
if /i "%~1"=="validate" goto validate
start "" "%viewer%" %args% --render-options gi1_brixelizer=true gi1_brix_accel=2
exit /b

:benchmark
for %%i in (0 1 2 3 4 5) do (
    "%viewer%" %args% --benchmark-mode --benchmark-frames 512 --benchmark-first-frame 256 511 --benchmark-suffix SponzaSDF%%i --render-options gi1_brixelizer=true gi1_brix_accel=%%i
    if errorlevel 1 exit /b 1
)
exit /b

:validate
set "GI1_VALIDATE_BRICKS=1"
for %%i in (1 2 3 4 5) do (
    "%viewer%" %args% --benchmark-mode --benchmark-frames 40 --benchmark-suffix SponzaCheck%%i --render-options gi1_brixelizer=true gi1_brix_accel=%%i >"out\SponzaCheck%%i.log" 2>&1
    if errorlevel 1 exit /b 1
    findstr /c:"Bricks " "out\SponzaCheck%%i.log"
)
