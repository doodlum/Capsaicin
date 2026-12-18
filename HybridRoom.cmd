@echo off
cd /d "%~dp0"
start "" "out\vs\bin\Release\scene_viewer.exe" --width 1440 --height 810 --start-scene-index 0 --start-environment-map-index 2 --load-external-scene assets/CapsaicinTestMedia/breakfast_room/MirrorRoom.gltf --start-camera-index 0 --user-camera-position 0.62 1.16 -0.42 --user-camera-lookat 0.04 0.80 -1.55 --render-options gi1_brixelizer=true gi1_brix_mode=3 gi1_glossy_reflections_halfres=false gi1_glossy_reflections_denoiser_mode=2 gi1_glossy_reflections_cleanup_fireflies=false gi1_disable_specular_materials=false

