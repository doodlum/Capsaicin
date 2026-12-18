@echo off
setlocal
cd /d "%~dp0"
rem Passes 0 through 3 cover probes, multibounce, shadows and reflections.
rem The check compares the same rays at frames 16 and 32. Do not use for timings.
set GI1_VALIDATE_SW=1
start "" /wait "out\vs\bin\Release\scene_viewer.exe" --width 1440 --height 810 --start-scene-index 0 --start-environment-map-index 2 --load-external-scene assets/CapsaicinTestMedia/breakfast_room/MirrorRoom.gltf --start-camera-index 0 --user-camera-position 0.62 1.16 -0.42 --user-camera-lookat 0.04 0.80 -1.55 --benchmark-mode --benchmark-frames 40 --benchmark-suffix HitCheck --render-options gi1_disable_specular_materials=false gi1_tinybvh=true gi1_glossy_reflections_halfres=false gi1_glossy_reflections_denoiser_mode=2 gi1_glossy_reflections_cleanup_fireflies=false >out\validate-mirror.log 2>&1
findstr /C:"SW validation" out\validate-mirror.log
endlocal

