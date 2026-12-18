Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force out | Out-Null
$n=(Resolve-Path ../third_party/NRD).Path.Replace('\','/')
$dir="$($PWD.Path.Replace('\','/'))/out/nrd"
 cmake -S $n -B $dir -G "Visual Studio 18 2026" -A x64 -DNRD_STATIC_LIBRARY=ON -DNRD_EMBEDS_DXIL_SHADERS=ON -DNRD_EMBEDS_SPIRV_SHADERS=OFF -DNRD_EMBEDS_DXBC_SHADERS=OFF -DNRD_SUPPORTS_ANTIFIREFLY=ON -DNRD_SUPPORTS_DISOCCLUSION_THRESHOLD_MIX=OFF -DNRD_SUPPORTS_HISTORY_CONFIDENCE=OFF -DNRD_SUPPORTS_QUAD_INTRINSICS=ON "-DNRD_SHADERS_PATH=$dir/shaders" "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$dir/bin" "-DFETCHCONTENT_SOURCE_DIR_MATHLIB=$n/build/_deps/mathlib-src" "-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE=$n/build/_deps/shadermake-src" "-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE_DXC=$n/build/_deps/shadermake_dxc-src"
if ($LASTEXITCODE) {exit $LASTEXITCODE}
cmake --build $dir --config Release --target NRD --parallel 6
if ($LASTEXITCODE) {exit $LASTEXITCODE}
# REBLUR's performance mode is a compile-time switch, so build it again as NRD_perf.dll for
# gi1_nrd_performance. The two configurations share the generated Shaders/NRDConfig.hlsli,
# so they run one after the other and the static build is configured again at the end.
$perf="$($PWD.Path.Replace('\','/'))/out/nrd_perf"
$common=@("-DNRD_EMBEDS_DXIL_SHADERS=ON","-DNRD_EMBEDS_SPIRV_SHADERS=OFF","-DNRD_EMBEDS_DXBC_SHADERS=OFF","-DNRD_SUPPORTS_ANTIFIREFLY=ON","-DNRD_SUPPORTS_DISOCCLUSION_THRESHOLD_MIX=OFF","-DNRD_SUPPORTS_HISTORY_CONFIDENCE=OFF","-DNRD_SUPPORTS_QUAD_INTRINSICS=ON","-DFETCHCONTENT_SOURCE_DIR_MATHLIB=$n/build/_deps/mathlib-src","-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE=$n/build/_deps/shadermake-src","-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE_DXC=$n/build/_deps/shadermake_dxc-src")
cmake -S $n -B $perf -G "Visual Studio 18 2026" -A x64 -DNRD_STATIC_LIBRARY=OFF -DREBLUR_PERFORMANCE_MODE=ON "-DNRD_SHADERS_PATH=$perf/shaders" "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$perf/bin" @common
if ($LASTEXITCODE) {exit $LASTEXITCODE}
cmake --build $perf --config Release --target NRD --parallel 6
if ($LASTEXITCODE) {exit $LASTEXITCODE}
# The runtime output directory keeps this DLL out of the NRD checkout's _Bin, which LegitEngine uses.
$dll=Get-ChildItem -Path "$perf/bin" -Recurse -Filter NRD.dll | Select-Object -First 1
Copy-Item $dll.FullName "$perf/NRD_perf.dll" -Force
cmake -S $n -B $dir | Out-Null
exit $LASTEXITCODE
