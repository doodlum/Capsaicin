# Software tracing in Capsaicin GI-1

Run `MirrorRoom.cmd` from this checkout. The viewer opens at the mirror table with full-resolution reflections, no glossy denoiser and multibounce enabled. Pass `gi1_screen_cascades=false` to switch back to DXR (the **GI tracer** menu is gone; see GI-1 settings). The local **MirrorRoom-Compare.cmd** launcher uses a saved build with the optional PhysX BVH4 tracer as well.

## NVIDIA SHaRC in GI-1.2

Choose **Radiance cache → NVIDIA SHaRC** for a world tracer or a screen-space tracer with off-screen fallback. The default stays **GI-1 hash grid**. `SponzaRC.cmd sharc-hw` starts hardware RT, `sharc` starts opaque Brixelizer skip boxes and `sharc-hybrid` starts the 4×4 hybrid with shared ray pairs and half fallback. For native comparisons use `stock-hw` or `sdf`.

This checkout uses [SHaRC 1.8.3](https://github.com/NVIDIA-RTX/SHARC/tree/4e21b585c33c83d723ca9a1e11bbb1090d145793) under [NVIDIA's SDK license](https://github.com/NVIDIA-RTX/SHARC/blob/4e21b585c33c83d723ca9a1e11bbb1090d145793/License.md). The headers live in the ignored third_party directory. On a fresh checkout, review the license before using the optional SDK. From the Capsaicin root, install the pinned version before building the viewer and keep it available for runtime shader compilation.

```powershell
git clone https://github.com/NVIDIA-RTX/SHARC.git third_party/sharc
git -C third_party/sharc checkout --detach 4e21b585c33c83d723ca9a1e11bbb1090d145793
```

The selector is compiled when the headers are present. This path uses inline ray queries for DXR, the existing traversal for software rays, shader model 6.6 or later, native 16-bit types and 64-bit buffer atomics. Split RC and Sparse RC continue using their own lighting. Native reservoir resampling and hash-grid statistics are disabled while SHaRC is active.

- `gi1_sharc=true` replaces the native GI-1 cell update and resolve passes. Probe placement, sampling, filtering, denoising and glossy ray tracing remain in GI-1. Intersections are stored once for both cache updates and queries.
- `gi1_sharc_rate=4` updates one in four probe samples by default. With multibounce enabled, an update traces a cosine-weighted diffuse continuation and uses SHaRC path propagation. The cache stores RGB radiance with geometric-normal keys. It has 2,097,152 entries (80 MiB) plus a 16-byte record per possible probe ray. Accumulation and eviction windows are 32 frames.
- Queries reject hits closer than one voxel. Uncached diffuse hits use direct shading. Glossy hits first try previous-frame lighting and then the cache. Cold entries can leave dark reflections and RGB caching can lose directional detail.
- Set the environment variable `GI1_VALIDATE_SHARC=1` before launch to log update and hit counts at frames 32 and 192 and the reflection queue size at frame 192. These checks read back GPU buffers synchronously.

On the RTX 4080 at 1920×1080, default Sponza camera, Kiara Dawn and multibounce enabled, the final 256-frame GPU timing averages were as follows. Stationary variation is the median coefficient of variation for mean linear RGB in 120×68 downsampled tiles with brightness between 0.00015 and 0.05 over frames 496–512.

| Backend | GI-1.2 (ms) | Stationary variation |
|---|---:|---:|
| Native DXR | 3.137 | 0.086% |
| SHaRC DXR | 2.191 | 0.073% |
| Native Brixelizer | 3.709 | 0.119% |
| SHaRC Brixelizer | 2.529 | 0.096% |

Mean RGB increased by 1.5% for DXR and 1.0% for Brixelizer. The Brixelizer 99th percentile of variation rose from 3.60% to 4.15%. These measurements cover one stationary view.

## Conventional sparse radiance cascades

Run `SponzaRC.cmd sparse-hw` for DXR or `SponzaRC.cmd sparse` for Brixelizer skip boxes. In the viewer, select **Sparse RC (Chandra)** under **Experimental → World-space RC**. The command-line option is `gi1_sparse_rc=true`.

This follows [Chandra's SparseRc path](https://github.com/entropylost/chandra/blob/dce8a0b/src/algorithm/rc.rs). Visible surfaces allocate 6 cm world cells at the finest LOD. Each probe traces 32, 128, 512 or 2048 spherical intervals depending on cascade. The origins are pixel-weighted mean positions computed using fixed-point child sums. Far-to-near merging reuses one interval buffer. The native irradiance gather runs with uniform probe quality, single bounce and no Split history. Capsaicin supplies hit shading and glossy reflections. Brixelizer offsets origins along a representative visible normal to reduce self-intersection on its coarse SDF.

Default Sponza, Kiara Dawn, 1080p RTX 4080, GI-1.2 GPU average over the last 256 of 512 frames, single bounce. Sparse DXR measured 3.65–3.99 ms, Sparse Brixelizer 5.25 ms, full-rate Split DXR at 6 cm 3.89 ms and stock DXR 2.35 ms. Sparse traced 9,893,376 intervals with zero hash overflows at frame 32. SDF still has darker shadowed areas.

## Hybrid and world-space Split RC

Run `SponzaRC.cmd` for Split RC with Brixelizer skip boxes and multibounce. Optional arguments are `gather` (SDF), `gather-hw` (DXR), `split-hw`, `full-hw`, `stock-hw`, `hybrid`, `hybrid-hw`, `hybrid-tiny` and `screen`. The ordinary viewer defaults remain unchanged.

Use `SponzaRC.cmd sdf` for software RT alone, `hybrid` for the original 4×4 probe grid, `hybrid-fast` for 8×8, or `hybrid-16` for 16×16. **RC probe spacing** sets `gi1_rc_stride` to 4, 8 or 16. A zero value honors the earlier `gi1_rc_fast` flag. Fast RC preserves both near and far layers, angular resolution and GI-1 gather. Both 8×8 and 16×16 double the original march step and sample one mip coarser where available. This can soften thin occluders. Both paths reserve fallback queue entries once per active wave.

The `hybrid`, `hybrid-share`, `hybrid-fast` and `hybrid-16` launchers set the fallback fraction to 0.5. Changing probe spacing preserves the current fraction. All grid sizes weight the sampled off-screen radiance by inverse selection probability. Reduced fractions may add temporal noise. On default Sponza at 1080p with multibounce on an RTX 4080, GI-1.2 averaged 3.73 ms for SDF alone and 4.82 ms for 4×4 hybrid. Fast RC averaged 3.91 ms at full fallback, 3.56 ms at 75% and 3.32 ms at 50% over the last 256 of 512 frames.

At 4×4, `hybrid-share` enables **Share RC ray pairs** (`gi1_rc_share=true`). Each pair of adjacent azimuths shares a central screen-space march and keeps both far-field lookups. This reduces angular detail. The 50% fallback benchmark measured 4.25 ms without sharing and 3.80 ms with sharing. Use `hybrid-full` for full fallback. Set `GI1_VALIDATE_RC=1` to read back the primary fallback count at frame 32.

At 50% fallback on the same Sponza benchmark, 16×16 measured 3.07–3.10 ms against 3.30 ms for 8×8. Mean captured linear RGB fell about 4.3% with 16×16 and more shadow pixels approached black.

**Screen-space RC** exposes **Off-screen fallback**. The option `gi1_rc_fallback` selects no fallback (0), inline DXR (1), opaque Brixelizer skip boxes (2) or TinyBVH (3). The hybrid paths compact directions that exit the viewport with at least `gi1_rc_threshold` transmission (default 0.25). The rotating fraction `gi1_rc_fraction` defaults to 1. Only projected directions landing on a visible background pixel receive screen-space sky. Untraced off-screen directions retain their existing cascade lighting without any environment estimate. A traced miss can still receive environment lighting. The traced ray starts at the visible surface because the filtered interval has no exact exit point. This can include occluders inside the view. After GI-1 resolves the world-space cache, transmission weights the traced contribution. The chosen backend also handles cache rays and glossy tracing.

**World-space RC → Split RC** uses `gi1_split_rc=true` with the selected world-space backend. It implements single-bounce and multibounce diffuse lighting from [Chandra dce8a0b](https://github.com/entropylost/chandra/tree/dce8a0b), following `algorithm/trace.rs`, `algorithm/rc.rs` and the 32-direction path in `algorithm/splat.rs`. The reference Sponza settings use centimetres. The original Sponza spacing converts to 0.06 scene units. The performance preset uses 0.10 and a 12-unit LOD radius. The four pools have 131072, 32768, 8192 and 2048 slots. Multibounce with spacing below 0.09 expands the last pool to 4096.

1. Allocate sparse probes from visible pixels, blend adjacent distance LODs at the boundaries and allocate their cascade ancestors. Propagate ray counts upward and distribute contiguous R2 sequence offsets downward.
2. Trace one hemisphere ray per selected visible pixel. Deposit transmission in the nearer intervals and hit radiance in the terminating interval. The first interval ends at spacing times sqrt(32 / 4π). Each successive interval reaches four times farther.
3. Carry weighted fluence across consecutive frames by world key, with 0.97 decay above two samples per direction. Merge back to front using quality-weighted trilinear parent interpolation and four-to-one angular reduction.
4. Convolve the 32 base directions into 6×6 octahedral irradiance tiles with wrapped borders. Sample them using the geometry normal and interpolate the eight spatial neighbours. Write irradiance directly, bypassing GI-1's screen probe gather and diffuse denoiser.

For comparison, select **GI-1 gather** under **World-space Split RC** or set `gi1_split_gather=true`. This keeps the full Split trace and merge. Instead of step 4, it samples the merged base directions at each GI-1 probe seed. It interpolates angular bins and neighbouring world probes, tracks mean reciprocal distance (1 / (1 + distance)) for reprojection and leaves unsupported directions to GI-1's backup estimate. GI-1 then blends, filters, projects to SH, interpolates and denoises the result. The separate GI-1 cache shading pass stays disabled. Changing gather resets probe history.

Capsaicin supplies the G-buffer, materials, environment, direct light sampling, reflection passes and final composite. This differs from Chandra's custom emitters, sun, material overrides and scene assets. The GPU implementation uses fixed-point frame sums, half-precision mean fluence and two alternating history tables. The buffers and irradiance atlas add about 787 MiB at 1080p with the performance preset. Full rate with 6 cm spacing uses about 977 MiB including the enlarged top level and hit buffer. Each level has bounded capacity, 32 hash attempts and a packed world key with 10/9/10 coordinate bits plus three LOD bits. Use `GI1_VALIDATE_SPLIT=1` to log probe demand, ray count and insertion failures at frame 32. This adds a synchronous readback before the benchmark window.

### Stationary Split RC stability

The native Split gather accumulates diffuse light at each pixel while the unjittered camera is stationary. The blend starts with a running average and caps history at a weight of 64. Motion, depth and normal tests reject changed surfaces. The filter uses GI-1's existing color buffers and leaves the multibounce probe field untouched. This can slow lighting changes on stationary surfaces. Sparse RC and the optional GI-1 gather bypass this filter.

On Sponza at 1080p, hardware RT, 1 per 4×4, multibounce on and specular disabled, median relative brightness deviation across 120×68 downsampled image tiles fell from 0.137% to 0.036% over frames 496–512. The measurement used tiles with mean linear RGB between 0.00015 and 0.05. GI-1.2 timings were 1.386 and 1.388 ms in these runs.

### Secondary bounce

**Use Multi Bounce** (`gi1_use_multibounce`) enables the [Chandra secondary ray pass](https://github.com/entropylost/chandra/blob/dce8a0b/src/algorithm/trace.rs). It traces hemisphere rays from previous primary hits with their flat normals and deposits into probes two LODs coarser. Secondary probes remain available for ten frames after sampling. Hit shading uses the last merged diffuse field multiplied by surface albedo in addition to direct light. This is temporal feedback and can propagate additional bounces over time. The first frame has no secondary hits. GI-1 reservoir resampling stays unavailable for Split RC.

- `SponzaRC.cmd split-hw` selects DXR with the native Split gather, 10 cm probe spacing and one rotating primary sample per 2×2 pixels. One of four primary lanes in each 4×4 block saves a hit for the next frame. Interleaved tracing samples the previous cosine-convolved irradiance atlas. Smaller budgets can lose detail and respond more slowly to changes.
- `SponzaRC.cmd full-hw` selects 6 cm spacing and full rate. It retains all primary hits and evaluates the reference 32-direction cosine sum. The optional GI-1 gather uses the irradiance atlas for secondary feedback at all rates.
- **Split ray rate** (`gi1_split_stride`) accepts 1, 2, 3 and 4. Full rate is 1. Other values select one primary sample per stride² pixels, with one secondary opportunity per four primary samples. Probe allocation and final output remain full resolution.
- `SponzaRC.cmd stock-hw` selects conventional GI-1 DXR with multibounce. Changing modes, sample rates or spacing resets Split history.

### Multibounce timings

Release build, RTX 4080, 1920×1080, default Sponza Main camera, Kiara Dawn, stationary, frames 256–511. Two runs each for stock and the default Split DXR preset, one for each other row. GI-1 includes glossy reflections. The full-rate preset is more expensive than stock. The faster preset trades spatial and temporal sampling density for speed.

| Backend and gather | Primary stride | Spacing | GI-1 ms | Frame ms |
| --- | ---: | ---: | ---: | ---: |
| Stock GI-1 DXR | Standard | — | 3.286–3.308 | 4.866–4.906 |
| Split DXR, native gather | 2 | 10 cm | 2.539–2.545 | 4.087–4.150 |
| Split DXR, native gather, secondary off | 2 | 10 cm | 2.139 | 3.764 |
| Split DXR, native gather | 1 | 6 cm | 6.425 | 7.970 |
| Split DXR, GI-1 gather | 2 | 10 cm | 3.339 | 4.920 |
| Split DXR, GI-1 gather | 3 | 10 cm | 2.942 | 4.507 |
| Split SDF, native gather | 2 | 10 cm | 2.825 | 4.410 |

With `GI1_VALIDATE_SPLIT=1`, the first DXR performance run assigned 513,927 primary samples and traced 125,649 secondary rays at frame 32. The full-rate run assigned 2,055,825 and traced 2,010,122 respectively. The secondary-off control logged zero secondary rays. All of these runs stayed within the pool capacities with zero reported hash insertion failures.

### Earlier single-bounce gather comparison

The following runs use the same Release build and default Sponza Main camera at 1080p on the RTX 4080. Each row measures the last 256 of 512 frames. GI-1 includes reflections, whose scheduling also differs between gathers.

| Backend | Gather | GI-1 ms | Frame ms |
| --- | --- | ---: | ---: |
| Split DXR | Reference | 4.006 | 5.561 |
| Split DXR | GI-1 | 4.758 | 6.353 |
| Split SDF | Reference | 4.602 | 6.176 |
| Split SDF | GI-1 | 5.235 | 6.827 |

Screen-space RC without off-screen lighting measured 2.971 ms for GI-1 and 4.456 ms per frame. The courtyard is very dark with no fallback. DXR fallback measured 4.438 and 6.038 ms respectively.

### Earlier baseline before removing the off-screen estimate

Stationary default Sponza, Main camera, RTX 4080, 1920×1080, last 256 of 512 frames. Times include glossy lighting. Three runs for the hybrid DXR and SDF rows, one for the other rows.

| Mode | GI-1 ms | Frame ms |
| --- | ---: | ---: |
| GI-1 DXR | 3.256 | 4.841 |
| GI-1 SDF | 3.654 | 5.272 |
| Screen RC | 3.254 | 4.826 |
| Hybrid DXR | 4.236–4.399 | 5.820–5.970 |
| Hybrid SDF | 4.675–4.874 | 6.253–6.475 |
| Hybrid TinyBVH | 5.198 | 6.767 |
| Split DXR | 4.018 | 5.587 |
| Split SDF | 4.647 | 6.237 |

Both Split runs reported 58,232 / 17,958 / 5,218 / 1,494 probes and 2,055,825 primary diffuse rays at frame 32, within capacity and with zero failed hash insertions. SDF allocation, trace/deposit, merge and gather cost 0.570, 2.072, 0.716 and 0.242 ms respectively. Switching to DXR reduced trace/deposit to 1.593 ms. SDF showed more dark speckling. These timings supersede the earlier reduced-ray prototype.

### Reference parity and paper extensions

`SponzaRC.cmd reference` is the closest match to the chandra reference (commit dce8a0b): native Split RC, one probe per pixel, 6 cm spacing, and `gi1_split_stabilize=false`, which turns off the display history filter the reference does not have. `full-hw` is the same with the filter on. `SponzaChandra.cmd` starts the cheaper HH1 variant, which is not the reference algorithm.

Known remaining differences from the reference: a 32-bit probe key with 10/9/10 coordinate bits and 3 level bits instead of 18 bits per axis, 32 hash attempts, fixed-point energy clamped at 255, and Capsaicin's lights and materials instead of the reference sun and emitters. Reflection rays now read indirect light at their hit from the merged field. Before that, a shadowed hit was black and metallic surfaces flickered.

The options below implement the extensions and future work the paper lists. They apply to native Split RC only and all default to off.

| Option | Launcher | What it does |
| --- | --- | --- |
| `gi1_split_cm1=1 gi1_split_cm1_mode=1` | `full-ambient` | Screen-space march below the first interval, applied as an ambient term |
| `gi1_split_cm1=1 gi1_split_cm1_mode=2` | `full-contact` | The same march merged per direction with the base cascade |
| `gi1_split_specular=true` | `full-cones` | Cascade cones for roughness above 0.4. Smoother surfaces keep traced rays |
| `gi1_split_budget=16` | `full-budget` | Fixed number of base rays per probe |
| `gi1_split_adaptive=true` | `full-adaptive` | Fewer rays for settled probes, and history is dropped where lighting changes |
| `gi1_hybrid_reflections=true` | `full-ssr` | AMD SSSR march for glossy rays, then a world ray where it fails |

Sponza at 1080p on an RTX 4080 with multibounce, 128 frames, GI-1.2 time. MAE is against the reference preset.

| Variant | GI ms | MAE |
| --- | --- | --- |
| Reference | 6.5 to 6.8 | 0 |
| Stabilize on | 6.64 | 0.0002 |
| Ambient contact term | 8.20 | not comparable |
| Directional contact term | 8.82 | not comparable |
| Cone specular (old cones-only version) | 6.24 | 0.0004 |
| Budget 16 | 4.82 | 0.0002 |
| Budget 16 and adaptive | 4.19 | 0.0002 |
| Hybrid reflections (old march) | 7.09 | 0.0001 |

The adaptive mode keeps a fast and a slow average of each probe's ray luminance and stop level, and compares their gap with the measured noise. Two frames in a row must agree before a probe drops its history, which cut false alarms in a steady scene from a median of 179 probes per frame to 0 with the 16-ray budget. A probe inherits the verdict of its parent, because base probes see too few rays to decide alone. `GI1_SPLIT_TEST_FLIP=100` turns direct lighting off from frame 100. Six frames later the image error against the settled dark result was 0.0033 with adaptive and 0.0071 without, and after 16 frames 0.0022 against 0.0057. `GI1_VALIDATE_SPLIT=N` or `=A-B` logs the number of probes flagged as changed. Moving objects feed the same detector through the stop level, but that has not been tested.

The display history filter (`gi1_split_stabilize`) now follows surfaces while the camera moves. It used to be discarded on every moving frame. Motion-compensated frame-to-frame change during a walk, specular off, over the whole image:

| | Filter off | Filter on |
| --- | --- | --- |
| Plain | 0.0039 | 0.0035 |
| Budget 16 and adaptive | 0.0043 | 0.0036 |

Curtain flicker during the same walk comes mainly from GI-1's reflection filter on the gold trim: 0.0038 on the blue curtain, 0.0024 without specular and 0.0021 with ReBLUR. The `full-` presets other than `full-hw` therefore use ReBLUR. `VIEWER_TEST_MOVE="from to speed"` walks the camera in benchmark runs and `GI1_TEST_VIEW=Reflection` dumps a debug view.

Cascade -1 is subtle: a few percent at contacts even with 24 cm probes (`SponzaRC.cmd coarse` and `coarse-contact`). Earlier notes showed a stronger effect because probe rays used to start beyond cascade -1's range. Near walls they started behind the wall and saw the sky, which made the breakfast room four times too bright with multibounce. Rays now start at the surface. An occluder must also rise above the surface by more than a pixel footprint, which removed dark speckles on cloth.

Hybrid reflections use the hierarchical march and hit validation from AMD's FidelityFX SSSR 1.1.4. [ffx_sssr_march.hlsl](src/core/src/render_techniques/gi1/ffx_sssr_march.hlsl) is AMD's code with only the type names changed. [hybrid_ssr.hlsl](src/core/src/render_techniques/gi1/hybrid_ssr.hlsl) builds the depth pyramid and connects it. Rays keep GI-1's stochastic GGX sampling. A hit with at least 0.5 confidence takes last frame's lit colour, and every other ray is traced in the world. AMD's SSSR blends with an environment map instead. `gi1_hybrid_thickness` is in metres, default 0.1. It works with any inline ray tracing mode.

`gi1_hybrid_cones=true` (`SponzaRC.cmd full-ssr-cones`) replaces the world ray with the pixel's cascade cone, so no reflection rays are traced. The UI entry is **When the screen has no answer**. In Sponza the image differs from traced reflections by a mean of 0.0007, and total GI time is about the same as with world rays. Turning on `gi1_split_specular` alone used to have no visible effect on rough surfaces, because the composite replaced them with diffuse light.

`gi1_mirror` turns every surface into a perfect mirror in the Reflection debug view: 1 shows cascade cones (`SponzaRC.cmd mirror-cones`), 2 shows traced rays (`mirror-rays`), and 3 shows screen hits with cones wherever the march fails and no world rays (`mirror-ssr-cones`). The UI entry is **Perfect reflections (test view)**. Cones blur strongly because they can't be sharper than the probe directions. That is why they only serve rough surfaces.

In this Sponza view 47% of the glossy rays settle on screen, 35% find a hit that validation rejects and 18% leave the screen. **Hybrid view** (`gi1_hybrid_debug`) set to 1 shows these as green, magenta and red. Set to 2 it blacks out everything except screen hits (`SponzaRC.cmd mirror-ssr` does this on mirrors). Cyan is a hit missing from last frame, and white is a ray without a usable start. The image differs from world rays by a mean of 0.0002. Reflection tracing costs about 0.48 ms including the pyramid, against 0.28 ms for hardware rays alone.

`gi1_reflection_reblur` replaces the GI-1 reflection filters with a specular-only NRD ReBLUR instance: 1 traces a checkerboard of rays (`SponzaRC.cmd full-reblur`), 2 traces every pixel. It needs the optional NRD build, forces full-resolution reflection buffers, and works with any GI-1 mode that traces glossy rays, with or without hybrid reflections (`full-ssr-reblur`). [reblur_reflections.hlsl](src/core/src/render_techniques/gi1/reblur_reflections.hlsl) packs the samples and unpacks the result.

On Sponza with Split RC, ReBLUR keeps much more detail in floor and trim reflections than the à-trous filter. With TAA off the unfiltered mean is 0.0208, ReBLUR gives 0.0205 and the GI-1 filter 0.0198, so ReBLUR loses less energy. Reflection tracing plus denoising costs about 1.15 ms at full rate and 1.1 ms with the checkerboard, against 0.69 ms for the GI-1 filters at half resolution. NRD is now built with anti-firefly support, as NVIDIA ships it, but GI-1's firefly cleanup still runs first. Only a stationary camera has been tested.

The reflection kernel is at the 64-entry root signature limit. The depth pyramid, last frame's light and the tracer's parameters therefore share one atlas texture. Adding another resource to TraceReflections makes root signature creation fail without a message, and gfx then skips the dispatch.

Not implemented: running Split RC purely as a denoiser without hashing or extra storage, which the paper leaves as future work.

## Default Sponza acceleration comparison

Run `SponzaSDF.cmd` for Sponza with skip boxes. In GI-1 choose **Brixelizer / brick grid (opaque)**, **Brick traversal → SDF**, then **SDF acceleration**. The standard SDF default is still skip cubes. Changing the structure rebuilds the static field and clears GI history.

All three methods use the same scene-wide field, 48 steps, eight SDF samples per brick and identical ray-generation settings. Sponza has 21,146 occupied bricks. Alpha masks are opaque in the SDF. Index sizes exclude the shared 128 MiB atlas, surface IDs and temporary build data.

| gi1_brix_accel | Structure | Index bytes | Trace ms | Frame ms |
| ---: | --- | ---: | ---: | ---: |
| 0 | Skip cubes | 1,048,576 | 1.183 | 5.426–5.484 |
| 1 | 64-way tree | 150,120 | 1.252–1.254 | 5.530–5.561 |
| 2 | Skip boxes | 1,048,576 | 1.065–1.086 | 5.319–5.393 |

Two 512-frame runs per structure on an RTX 4080 at 1920 × 1080 with Sponza's Main camera, Kiara Dawn and default GI settings. Frame times cover the trailing 256 frames. Trace sums probe, multibounce, cache population and reflection timings, including shading in those passes. These stationary timings exclude construction. Run `SponzaSDF.cmd benchmark` for one pass per structure.

The tree builds three levels of 4×4×4 occupancy masks, folds empty parent spans into the leaves and stores occupied brick IDs in a compact array. Fetching all three levels at runtime cost 1.305 ms for the trace passes in an earlier test. Skip boxes start with the original empty cube and extend each face independently using a summed volume table. Six five-bit extents fit in the original map entry. This adds CPU build work.

Run `SponzaSDF.cmd validate` to compare the tree and skip boxes with skip cubes on identical biased rays at frames 16 and 32. The diagnostic uses `GI1_VALIDATE_BRICKS=1` and excludes DXR. Counters compare raw intersections before material lookup. Different skips can change which rays reach a surface within the fixed step budget. These comparisons measure agreement between tracers.

| Alternative | Rays | Missed cube hits | Additional hits | Different bricks on shared hits | Distance differences above tolerance |
| --- | ---: | ---: | ---: | ---: | ---: |
| Tree | 2,617,015 | 24 | 137 | 0 | 6 |
| Boxes | 2,617,412 | 0 | 612 | 0 | 21 |

Distance tolerance is 0.0001 times the greater of 1 and the cube hit distance. Validation traces both structures and synchronizes GPU readback, so leave it disabled when measuring speed.

### Voxel mask experiments

The three extra choices adapt ideas from [VoxelRT](https://github.com/dubiousconst282/VoxelRT/tree/alt-renderers) to the same static Sponza bake. Select them under **SDF acceleration** or set `gi1_brixelizer=true gi1_brix_accel=3` (or 4 or 5). These runs use the same benchmark settings as above, with skip boxes measured again for comparison.

| ID | Structure | Four trace passes (ms) | GI-1.2 (ms) | Frame (ms) |
| ---: | --- | ---: | ---: | ---: |
| 2 | Skip boxes + SDF | 1.060–1.080 | 3.684–3.689 | 5.272–5.298 |
| 3 | Boxes + voxel masks | 1.091–1.097 | 3.715–3.755 | 5.324–5.392 |
| 4 | Boxes + masks + SDF | 1.084–1.111 | 3.724–3.761 | 5.313–5.393 |
| 5 | Octant DF + voxel masks | 1.403–1.408 | 4.027–4.054 | 5.602–5.631 |

- Modes 3 and 5 pack each brick into eight 64-bit tiles. Rays step between nearest-sample cells and skip empty regions. The masks take about 2.6 MiB here, depending on the highest allocated brick ID. Both release the 128 MiB atlas after baking except during validation. Peak bake memory still includes the atlas.
- Mode 4 adds a conservative 4×4×4 mask per brick, about 0.33 MiB. It rejects empty ray segments before the original SDF march.
- Mode 5 replaces the 1 MiB box map with a 2 MiB grid of eight directional Manhattan distances per cell. The extra traversal work cost more on this scene.

For modes 3–5, `SponzaSDF.cmd validate` uses mode 2 on the same rays as the reference. The refined masks matched every sampled intersection within tolerance. The two nearest-sample variants changed distances on roughly 79% of shared hits. Skip boxes with SDF remain the launcher default.

GI-1 reconstructs probe origins from visible pixels and traces directly in world space for the software and DXR paths. Screen-space radiance cascades are a separate probe population option. These measurements include no screen-space prepass to filter out rays.

## SDFGI field tracer

Select **Software** under **Ray tracing**, pass `gi1_sdf_trace=true`, or run `SponzaRC.cmd sdf-trace`. `SponzaRC.cmd sdf-split` uses Split RC instead of screen probes. Every GI-1 ray, including shadow rays from hits and reflections, marches the cascaded distance field from Godot SDFGI. GI-1 keeps its own probes, radiance cache and shading.

The GPU builds the field from the scene's triangles. There is no CPU build and no readback. Only the field passes of SDFGI run: voxelization, the jump flood and scrolling. Each voxel stores the triangle that filled it. A hit returns that triangle's instance and primitive, so GI-1 shades it with the right material. The distance comes from the triangle's plane when the plane is within two voxels of the field's zero crossing. Otherwise the crossing itself is used.

- **Origin.** A surface fills its own voxel, so each ray starts 1.1 voxels off its surface, in the finest cascade that holds it. Where the field there is still near zero, the offset doubles.
- **Corners.** Near a corner the neighbouring surface's voxels reach the lifted origin too. The march then stopped at once on that surface, next to the pixel, and the hit was shaded with the pixel's own direct light. Walls glowed along every corner and skirting, and the breakfast room came out 1.5 times the path tracer's mean with SHaRC. When the doubled offset still lands in the field, the ray now goes to TinyBVH whole. Ending any hit within three voxels of the origin there instead fixed it equally but cost 1.3 ms more in Sponza.
- **Facing.** The march starts in open space, so every hit counts as front facing. A voxel can hold the far side of a thin wall.
- **Range.** Four cascades of 128 voxels, 0.1 m to 0.8 m. Rays that leave the outer cascade see the sky. Below 0.1 m the field no longer spans Sponza, and the image doubled in brightness at 0.05 m, so the slider stops at 0.1 m.
- **Thin geometry.** Voxelization samples voxel centres, so a triangle narrower than a voxel mostly falls out of the field. The breakfast room's blind did, and sky lit the room through it: 41% brighter than hardware RT. Filling every voxel such triangles touch closed the gaps between the slats too, and the room got 17% of its light. Triangles narrower than half a voxel and longer than four are now marked instead. Their voxels are solid in the field, so no ray passes them, and carry a flag. A ray that stops at a flagged voxel finishes exactly against the scene's triangles with TinyBVH, from three voxels before the stop. Rays through the slats then reach the sky, and rays that hit a slat stop there. Without TinyBVH, flagged voxels stay solid: thin geometry blocks too much light, but none leaks.

| 1920 × 1080, 600 frames | GI-1.2 (ms) | Median ratio to the path tracer | Within 25% of the path tracer |
| --- | ---: | ---: | ---: |
| Sponza, hardware RT | 2.74 | 1.02 | 73% |
| Sponza, TinyBVH | 3.98 | 1.02 | 73% |
| Sponza, SDFGI field | 3.78 | 0.92 | 63% |
| Sponza, Split RC hardware RT | 2.08 | 0.90 | 72% |
| Sponza, Split RC SDFGI field | 2.34 | 0.80 | 40% |
| Breakfast room, hardware RT | 2.11 | 0.83 | 52% |
| Breakfast room, TinyBVH | 3.48 | 0.83 | 52% |
| Breakfast room, SDFGI field | 3.55 | 0.79 | 48% |

The table rows are diffuse-only runs with multibounce on. Against hardware RT, the breakfast room is 5% darker in the mean and in the median, with 81% of pixels within 25%. Sponza is 3% darker in the mean and 11% in the median, mostly at wall bases and in the vaults. With glossy reflections on in Sponza, the reflection pass took 0.147 ms, against 0.060 ms with hardware RT and 0.140 ms with TinyBVH.

The exact finish costs speed where thin geometry is common. Before it, the field tracer took 3.31 ms in Sponza and 2.34 ms in the breakfast room, where the blind covers the window and most rays toward the sky stop at it. The breakfast room is now no faster than TinyBVH alone. Marking only longer triangles, over eight voxels, saved 0.03 ms in the breakfast room and 0.15 ms in Sponza, at no visible cost in either. Marking triangles over two voxels long cost 0.9 ms in the breakfast room. Lists of thin triangles per voxel, tested instead of TinyBVH, either overflowed and blocked the blind (0.29 of hardware RT) or, with overflow passed through, leaked (1.43).

The extra buffers take the Split RC trace and the reflection trace over D3D12's 64-DWORD root signature limit, and gfx dropped such kernels without a message, so both passes did nothing. gfx now moves a kernel's loose shader constants from root constants to its constant buffer pool when its root signature would exceed the limit, as it already did for constant blocks over 256 bytes.

Stationary timings exclude field updates. The field rebuilds a cascade when the camera crosses 8 of its voxels, 0.8 m for the finest. Forcing all four cascades to rebuild every frame cost 2.0 ms for voxelization and 3.8 ms for the jump flood, so one rebuild of the finest cascade costs about 1.5 ms. Accepting hits further from the surface, or moving rays to coarser cascades after 1.6 m to 3.2 m, saved under 0.1 ms and darkened the image.

### GI-1 settings

The GI-1 panel now shows only the settled choices:

- **Ray tracing.** Hardware, or Software: the field tracer with TinyBVH for thin geometry and corners.
- **Lighting.** GI-1 probes, or a ray per pixel denoised by ReBLUR: checkerboard, probabilistic, or two rays per pixel. ReBLUR modes take their bounce lighting from SHaRC.
- **ReBLUR performance mode.**
- **ReBLUR at half resolution.** See below.
- **Radiance cache.** GI-1's hash grid or SHaRC. Fixed to SHaRC under ReBLUR.
- **ReBLUR for reflections.** Shown with GI-1 probes and specular materials.
- **Screen space first.** Hybrid tracing for reflections, and for every ReBLUR ray.
- **Multibounce** and **Diffuse only**.

Everything else, including the world-space RC modes, Brixelizer, the screen cascades, voxel width, SHaRC rate, hybrid views and hash grid tuning, sits under a collapsed **Experimental** header and stays available on the command line. Choosing a lighting mode turns the world-space modes off. `SponzaRC.cmd nrd-sw` starts the software tracer with ReBLUR.

### Software tracing with ReBLUR

SHaRC and ReBLUR now run on the field tracer. SHaRC shades a hit where the ray met the surface, not at the triangle the voxel names, which can be the far face of a wall. The corner fix above made the largest difference. Specular on, multibounce on, 600 frames:

| 1920 × 1080 | GI-1.2 (ms) | REBLUR (ms) | Median ratio | Within 25% |
| --- | ---: | ---: | ---: | ---: |
| Sponza, hardware, GI-1 probes | 3.47 | | 1.03 | 46% |
| Sponza, hardware, ReBLUR checkerboard | 3.82 | 1.47 | 1.16 | 45% |
| Sponza, software, GI-1 probes | 4.71 | | 1.01 | 45% |
| Sponza, software, ReBLUR checkerboard | 6.87 | 1.37 | 1.00 | 49% |
| Sponza, software, ReBLUR probabilistic, performance | 6.74 | 1.24 | 1.01 | 45% |
| Breakfast, hardware, GI-1 probes | 2.43 | | 0.83 | 46% |
| Breakfast, software, GI-1 probes | 4.10 | | 0.93 | 52% |
| Breakfast, software, GI-1 + SHaRC | 3.48 | | 0.76 | 41% |
| Breakfast, software, ReBLUR checkerboard | 6.29 | 1.30 | 0.87 | 61% |

Before the corner fix, software ReBLUR in the breakfast room measured 1.54 times the path tracer's mean, and software GI-1 0.79 in the median. The darkness of hardware SHaRC in that room (0.61 in the median) remains.

In software mode the SHaRC passes cost more than ReBLUR does: each ray marches the field and some finish in TinyBVH. Software ReBLUR is the closest match in the breakfast room. In Sponza, software GI-1 probes are as close and 2.2 ms cheaper.

### Screen space first, scheduled as in Assassin's Creed Shadows

Running the hierarchical screen march inside the ray-query kernel cost about 1.4 ms at any march length (see above). Ubisoft's SIGGRAPH 2025 Advances talk on Assassin's Creed Shadows schedules the same idea differently:

- The screen march is its own pass. It sorts rays into a hit list, a miss list (march ended in open space), and a list for world tracing.
- Only the third list is traced in the BVH, starting from the last valid screen position, with a minimum distance of 0.05 m.
- Diffuse rays are traced at quarter resolution and specular rays at half resolution.
- Screen hits keep only the hit material; lighting is re-evaluated, not taken from the last frame.

The talk gives these figures for the RTX 4070 at 1440p: diffuse screen tracing 0.27 ms, world tracing 0.55 ms. GISharcIntersect is now split the same way when ReBLUR runs with **Screen space first**. GISharcScreen prepares each pixel and marches the screen. It stores the rays the screen answers and appends the rest to a list, with one atomic per wave. GISharcIntersect then traces only that list, dispatched indirectly. Sponza, hardware RT, ReBLUR checkerboard:

| March | Screen pass (ms) | World intersect (ms) | GI-1.2 (ms) | Median ratio | Within 25% |
| --- | ---: | ---: | ---: | ---: | ---: |
| No screen pass | | 0.45 | 3.97 | 1.16 | 45% |
| Same kernel as the ray query | | 1.92 | 5.05 | 1.05 | 55% |
| Split, 1 step | 0.27 | 0.38 | 4.05 | 1.16 | 45% |
| Split, 4 steps | 0.29 | 0.38 | 4.05 | 1.16 | 45% |
| Split, 16 steps | 0.42 | 0.45 | 4.22 | 1.16 | 45% |
| Split, 32 diffuse / 128 specular steps | 1.35 | 0.38 | 5.00 | 1.08 | 52% |
| Split, software tracer, 32 / 128 | 1.30 | 1.59 | 7.39 | 0.93 | 48% |

These are the timings before the march stopped at the screen edge (see Other tracing optimisations), which brought the split screen pass to 0.86–1.04 ms. The split moved the cost and did not remove it. The fused kernel was slow because the march is, not because it shared a kernel with ray queries. On an RTX 4080, hardware rays are cheap: removing the rays the screen answers saves 0.07 ms of a 0.45 ms trace. In software mode it saves 0.5 ms of tracing and 0.3 ms of SHaRC updates, still less than the 1.3 ms march.

Screen space first is a quality option, not a speed one. The improvement appears only with long marches. Up to 16 steps the march finds nothing the world ray would not, and the image is the same as without it. With 32 steps and more, screen hits replace SHaRC's estimate with last frame's lit image, which matches the path tracer better. Ubisoft's march is cheaper per ray because it is shorter and runs at quarter resolution for diffuse rays. ReBLUR here needs a ray per pixel.

Looking last frame's light up at every world hit the camera can see, instead of marching, cost 0.30 ms for the whole screen pass. It darkened Sponza to 0.84 of the path tracer in the median, so it is not kept. Why the screen light reads darker there than at the march's hits is not yet understood.

## TinyBVH

The software path reads the active scene's index, vertex and transform buffers and builds a world-space [TinyBVH](https://github.com/jbikker/tinybvh/tree/58439efd892f6738f7ffc4e7fcf3cd50ecb9a3b2) compressed eight-way BVH. The HLSL traversal adapts the upstream Slang kernel. The two triangle edge vectors carry Capsaicin's original instance and primitive identifiers for material lookup and alpha testing.

The header checkout belongs at `third_party/tinybvh` and must include the companion headers. Configure CMake with `-DGI1_ENABLE_PHYSX=OFF` to build without the PhysX SDK. Set `gi1_tinybvh=true` in the viewer render options. The viewer itself still uses a DXR-capable D3D12 device. Scene geometry changes can stall for GPU readback and a CPU rebuild. The timings below cover a stationary scene.

## Mirror Room measurements

RTX 4080 at 1440 × 810 with Kiara Dawn, 512 frames per run. The frame column is the viewer's trailing 256-frame average. The GI column is GPU time for the GI-1.2 technique. The trace column sums the probe, multibounce, radiance cache population and reflection passes. All times are in milliseconds.

| Tracer | Frame | GI | Trace | Reflections |
| --- | ---: | ---: | ---: | ---: |
| Hardware DXR | 2.341 | 1.236 | 0.296 | 0.096 |
| PhysX binary | 4.582 | 3.818 | 2.950 | 0.815 |
| PhysX four-way | 4.163 | 3.389 | 2.525 | 0.726 |
| TinyBVH CWBVH8 | 3.189 | 2.428 | 1.556 | 0.402 |

Run `ValidateMirrorRoom.cmd` to compare the same rays with DXR at frames 16 and 32. The output goes to `out/validate-mirror.log`. This extra diagnostic traces both paths and synchronizes for readback. Leave `GI1_VALIDATE_SW` unset for performance tests.

## Brixelizer opaque baseline

Run `BrixelizerRoom.cmd`, pass `gi1_brixelizer=true`. All four GI-1 passes use the SDF. Alpha masks are treated as solid. The viewer still requires a DXR-capable device. The optional simultaneous DXR validation path caused device loss in development and is disabled for this mode.

FidelityFX SDK 1.1.4 bakes one static 64³ brick map covering the scene. Mirror Room uses 22,118 populated bricks at 0.08 scene units each. The CPU computes the Chebyshev distance to occupied cells once. Each empty entry stores a safe skip radius. The shader steps across those empty cubes and samples the AMD atlas inside occupied bricks. It limits traversal to 48 cells or skips and eight samples per brick. Shadow rays skip material lookup. For other hits one representative triangle per brick supplies approximate material attributes. Thin geometry and sharp reflections can differ from DXR.

The 128 MiB atlas, 1 MiB skip map, 2 MiB material table and grid parameters persist. Geometry or transform changes force a synchronous rebuild with GPU readbacks and temporary scratch memory. The single bake has a 32,768-brick budget. Denser or larger scenes may lose detail or miss geometry. These measurements exclude setup and apply to a stationary scene.

### Mirror Room comparison

RTX 4080, Kiara Dawn, full-resolution mirror reflections without glossy denoising, multibounce enabled. Each run used `--benchmark-mode --benchmark-frames 512 --benchmark-first-frame 256 511` with the camera from `BrixelizerRoom.cmd`. Times are in milliseconds. Trace includes the same four passes as above. Each backend generated its own secondary rays.

| Resolution | Backend | Frame | GI | Trace | Reflections |
| --- | --- | ---: | ---: | ---: | ---: |
| 1440 × 810 | DXR | 2.520 | 1.235 | 0.295 | 0.097 |
| 1440 × 810 | TinyBVH | 3.194 | 2.433 | 1.560 | 0.400 |
| 1440 × 810 | Brixelizer | 2.612 | 1.795 | 0.865 | 0.174 |
| 1920 × 1080 | DXR | 3.194 | 1.903 | 0.571 | 0.153 |
| 1920 × 1080 | TinyBVH | 4.711 | 3.442 | 2.170 | 0.554 |
| 1920 × 1080 | Brixelizer | 3.930 | 2.655 | 1.325 | 0.232 |

The SDF uses the original scene-wide resolution, up to 48 traversal steps per ray and up to eight samples per occupied brick. Lower settings produced visible light leaks and reflection errors in Mirror Room.

### Triangle experiments

Run `HybridRoom.cmd` for SDF lighting and TinyBVH reflections. The **Brick traversal** menu maps to `gi1_brix_mode` with `gi1_brixelizer=true`. Each change recompiles shaders and rebuilds the static scene. All modes treat cutouts as solid.

| Mode | Method | Frame (ms) | GI (ms) | Reflections (ms) |
| --- | --- | ---: | ---: | ---: |
| 0 | SDF | 3.933 | 2.654 | 0.236 |
| 1 | SDF + local triangle reflections | 5.260 | 4.007 | 1.551 |
| 2 | Triangle grid for all rays | 11.059 | 9.808 | 1.563 |
| 3 | SDF + TinyBVH reflections | 4.034 | 2.750 | 0.542 |

These are separate 512-frame runs on the same RTX 4080 at 1920 × 1080, using the Mirror Room settings above. The reflection pass in mode 3 cost 0.306 ms more than mode 0. Other passes varied, particularly probe population, so the total frame difference was smaller.

Modes 1 and 2 bin world-space triangles by conservative triangle-box overlap. Each brick contains a stackless binary tree with up to four triangles per leaf. Mirror Room produced 386,924 references in 15,484 bricks. The median was one triangle, the 95th percentile was 102 and the maximum was 6,503. Tree records used 21.3 MiB plus 2 MiB of ranges. Mode 1 tests triangles in SDF candidate bricks for reflections and continues if they miss. SDF errors can still hide valid hits. Mode 2 builds occupancy directly from the triangle bins and skips SDK atlas creation entirely. Mode 3 uses the global TinyBVH tree for every reflection ray and requires the TinyBVH headers at build time. The three other passes stay on the SDF.

### Building the optional backend

Extract the SDK 1.1.4 `sdk` directory under `third_party/ffx114`. Run these commands from the Capsaicin root in a configured Windows development environment. CMake detects the built SDK when configuring Capsaicin.

```powershell
cmake -S third_party/ffx114/sdk -B out/brix -DFFX_API_BACKEND=DX12_X64 -DFFX_BRIXELIZER=ON -DFFX_BRIXELIZER_GI=ON -DFFX_AUTO_COMPILE_SHADERS=1 -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build out/brix --config Release --target ffx_brixelizer_x64 ffx_brixelizergi_x64 ffx_backend_dx12_x64 --parallel 5
cmake -S . -B out/vs -DGI1_ENABLE_PHYSX=OFF -DCAPSAICIN_DOWNLOAD_TEST_MEDIA=OFF
cmake --build out/vs --config Release --target scene_viewer --parallel 6
```

## NRD main rays

Run BuildNRD.ps1 with the sibling third_party/NRD checkout and its configured build/_deps. It builds the static NRD library and a second copy, `out/nrd_perf/NRD_perf.dll`, with REBLUR's performance mode. Reconfigure Capsaicin and build scene_viewer Release; the build copies the DLL next to the viewer. In GI-1 choose the regular tracer and change **Main traces**. These modes replace the probe gather and GI-1's filters with per-pixel cosine diffuse and GGX specular rays, SHaRC for the lighting at their hits, and one joint ReBLUR instance.

| `gi1_nrd` | Main traces | Rays per pixel | Launcher |
| --- | --- | ---: | --- |
| 1 | ReBLUR checkerboard: diffuse and specular alternate on a checkerboard | 1 | `nrd-hw`, `nrd` (Brixelizer) |
| 2 | ReBLUR 2 rays/pixel: one ray per lobe | 2 | `nrd-full-hw`, `nrd-full` |
| 3 | ReBLUR probabilistic: each pixel picks one lobe | 1 | `nrd-prob` |

ReBLUR runs with the settings NVIDIA's NRD sample uses:
- anti-firefly on, and quad intrinsics compiled in;
- history clamping at 1.5 sigma;
- material ID 1 for metals (metallicity over 0.5), packed with the normals, which keeps metals out of the diffuse filters of dielectrics;
- NRD's default 30 and 50 pixel prepass;
- **adaptive accumulation**, on by default (`gi1_nrd_adaptive`): 0.33 s of frames, at most 60 and no more than the frames since the last reset, a fifth of that in the fast history, and stabilization over the same length. Turned off, the history is the sample's fixed 31 frames and 7 fast.

Probabilistic mode follows the sample's lobe choice. Each pixel evaluates its material and estimates how much energy each lobe reflects: the specular lobe from Karis' fit of the split-sum environment term, the diffuse lobe from albedo times what the specular lobe leaves. The diffuse probability is the diffuse share. A lobe under 0.5% is never traced, and otherwise the probability is kept between 1/4 and 3/4. The choice uses 4×4 Bayer dithering with a screen-wide Weyl offset each frame, so every 3×3 block holds both lobes, and ReBLUR rebuilds the skipped lobe's hit distance from its neighbours (`AREA_3X3`). The sample sent is divided by the chance of tracing it.

**REBLUR performance mode** (`gi1_nrd_performance`, `nrd-perf`) loads `NRD_perf.dll` instead of the linked library. NRD makes it a compile-time switch, mainly bilinear instead of Catmull-Rom history fetches. It also applies to `gi1_reflection_reblur`.

**Hybrid reflections** (`gi1_hybrid_reflections`, `nrd-ssr`) now also work with these modes. Each ray first marches AMD's hierarchical depth buffer. A hit the validation trusts takes last frame's light at that pixel, and the rest are traced in the world. Diffuse rays march at most 32 steps, specular rays 128.

At 1920×1080 in Sponza, Kiara Dawn, on an RTX 4080, these are 600-frame stationary runs with specular on and multibounce on, compared with the path tracer. Flicker is the median frame-to-frame change over the last 16 frames, relative to the pixel's mean.

| Mode | GI-1.2 (ms) | SHaRC (ms) | ReBLUR (ms) | Median ratio | Within 25% | Flicker p90 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| GI-1 probes, no NRD | 3.44 | | | 1.04 | 46% | 0.005 |
| Checkerboard | 3.81 | 2.12 | 1.42 | 1.16 | 45% | 0.005 |
| Checkerboard, performance mode | 3.54 | 2.10 | 1.18 | 1.15 | 46% | 0.006 |
| 2 rays/pixel | 5.41 | 3.74 | 1.39 | 1.19 | 40% | 0.006 |
| Probabilistic | 4.20 | 2.42 | 1.50 | 1.19 | 38% | 0.006 |
| Probabilistic, performance mode | 3.78 | 2.23 | 1.26 | 1.17 | 39% | 0.007 |
| Probabilistic, fixed 31 frames | 3.99 | 2.23 | 1.49 | 1.20 | 37% | 0.006 |
| Checkerboard, hybrid, 128 diffuse steps | 5.05 | 3.27 | 1.38 | 1.05 | 55% | 0.006 |
| Checkerboard, hybrid, 32 diffuse steps | 4.58 | 2.81 | 1.39 | 1.08 | 52% | 0.005 |
| Checkerboard, hybrid, 8 diffuse steps | 4.56 | 2.80 | 1.39 | 1.16 | 45% | 0.005 |

The old settings (anti-firefly compiled out, 24 frames, prepass 16 and 24 px with the checkerboard and none at full rate) took 1.39 ms of ReBLUR with the checkerboard, 0.14 ms less, at 41% within 25%.

- **Performance mode** saves 0.24 ms of ReBLUR, 17%, and changes neither brightness nor the stationary image measurably.
- **Probabilistic sampling** costs more than the checkerboard here: 0.08 ms more ReBLUR for hit distance reconstruction, plus a material evaluation per pixel. It is no closer to the path tracer.
- **Adaptive accumulation** gives the same stationary image and cost. It only matters at other frame rates and in motion, which these runs do not test.
- **Hybrid** brings the image closest to the path tracer, because screen hits carry last frame's complete lighting. But the screen march costs more than the ray it replaces: SHaRC Intersect goes from 0.45 to 1.9 ms. Capping diffuse rays at 8 steps still left 1.33 ms, so most of the cost is in adding the screen tracer to the ray query kernel, not in the march. A separate screen pass that hands only its misses to the ray kernel would show whether that holds. With TinyBVH the same holds: Intersect goes from 2.9 to 4.4 ms.
- **SHaRC's cache update**, about 1.1 ms at 1 in 4, is the largest single cost of these modes. Its rate is the main lever after ReBLUR itself.

In the breakfast room, every ReBLUR mode reaches only 0.66 to 0.69 of the path tracer's mean, against 0.93 for GI-1's probes. GI-1's probes with SHaRC and no ReBLUR give 0.71, so the energy is lost in SHaRC's lighting of this mostly indirectly lit room, not in ReBLUR.

### Half resolution ReBLUR

`gi1_nrd_half=true`, or **ReBLUR at half resolution** in the panel, runs ReBLUR on a half resolution grid. With the checkerboard that is one ray per eight pixels, the budget of Ubisoft's quarter resolution diffuse rays.

- Each 2×2 block traces from its top left pixel.
- ReBLUR's guides and motion vectors are written on the half resolution grid.
- The denoiser is REBLUR_DIFFUSE_SPECULAR_SH, which keeps a direction with each lobe's radiance.
- GIUnpackNrd blends the SH of the nine nearest half resolution samples, weighted by distance, depth (2%) and geometric normal. It then resolves them with the pixel's own shading normal: NRD_SH_ResolveDiffuse for diffuse, NRD_SG_ResolveSpecular for specular. Normal maps and edges keep full resolution detail.

1080p, 600 frames, specular on, multibounce on:

| | GI-1.2 (ms) | REBLUR (ms) | Median ratio | Within 25% |
| --- | ---: | ---: | ---: | ---: |
| Sponza, GI-1 probes | 3.44 | | 1.04 | 46% |
| Sponza, ReBLUR checkerboard | 3.67 | 1.39 | 1.16 | 45% |
| Sponza, half, checkerboard | 1.69 | 0.51 | 1.05 | 60% |
| Sponza, half, probabilistic | 1.79 | 0.52 | 1.07 | 55% |
| Sponza, half, 2 rays per pixel | 2.14 | 0.47 | 1.08 | 57% |
| Sponza, half, checkerboard, screen space first | 2.07 | 0.44 | 1.00 | 63% |
| Sponza, software, ReBLUR checkerboard | 6.80 | 1.37 | 1.00 | 49% |
| Sponza, software, half | 2.66 | 0.44 | 0.91 | 53% |
| Breakfast, software, ReBLUR checkerboard | 6.29 | 1.30 | 0.87 | 61% |
| Breakfast, software, half | 2.65 | 0.45 | 0.86 | 60% |
| Breakfast, hardware, half | 1.33 | 0.54 | 0.60 | 13% |

Half resolution costs less than half, and matches the path tracer better than full resolution in Sponza. Flicker p90 stays at 0.005–0.006. The upsample costs 0.13 ms. The breakfast room with hardware SHaRC is as dark as at full resolution (0.61); that predates this work.

### Other tracing optimisations

- **Screen march.** AMD's hierarchical march never left its loop when the ray left the screen: depth reads clamp to the edge, so such rays used every step, up to 128. It now stops at the screen edge. The screen pass went from 1.35 to 0.86–1.04 ms, with the same image.
- **Atlas offsets.** Each depth read recomputes its level's place in the atlas with a short loop. A per-ray table of offsets was slower (0.99 ms), since dynamic indexing into a thread's array costs more than the loop.
- **Diffuse march range.** Limiting diffuse rays to 1–8 m changed the screen pass by no more than noise (0.82–0.89 ms) and, under 4 m, lost some of the improvement. The limit is available as `NRD_SSR_DIFFUSE_RANGE` in gi_sharc.hlsl and is off.
- **SHaRC update rate.** At 1 update in 16 rays instead of 4, the update pass in Sponza fell from 0.99 to 0.56 ms; at 1 in 8 in software mode, from 2.41 to 1.65 ms. Still images did not change. What it costs is reaction time to lighting changes, which these tests do not measure, so the default stays at 4.
- **Field-only second bounces.** Tracing SHaRC's second-bounce rays against the field only, without the TinyBVH finish at thin geometry, saved 0.1–0.4 ms. In the breakfast room the blind then blocks the sky in the cache, and the room fell to 0.68 of the path tracer. Not kept.

### What the gather costs

GI-1's default path in the same Sponza run spends its 3.44 ms as follows:

| Stage | Passes | ms |
| --- | --- | ---: |
| Rays and radiance cache | Populate screen probe and multibounce cells, reservoirs, populate and update the radiance cache, resolve cells, trace reflections | 1.74 |
| Screen probe placement | Reproject, lookup, spawn, patch, sample, purge, light sampler | 0.41 |
| Diffuse gather and filter | Blend, reorder, mask, filter, project, interpolate screen probes; reproject and filter GI | 0.62 |
| Reflection denoising | Firefly marking and cleanup, four à-trous passes, reprojection | 0.48 |
| Resolve | ResolveGI1 | 0.17 |

The gather and both denoisers together cost 1.10 ms. ReBLUR, which replaces all three, costs 1.42 ms with the checkerboard and 1.18 ms in performance mode. In GI-1 the gather is cheap and the rays are not: interpolating the screen probes (0.22 ms) and the last à-trous pass (0.24 ms) are the largest filter passes, while updating the radiance cache alone takes 0.80 ms. With TinyBVH the filter costs stay the same and the cell population passes grow from 0.26 to 1.49 ms.

## Chandra HH1 in GI-1.2

Launch SponzaChandra.cmd or run SponzaRC.cmd chandra for the diffuse comparison. Both chandra and stock-diffuse disable specular materials and use multibounce. Switch World-space RC between Off and Chandra HH1 + glossy to compare in the viewer. The specular material toggle overrides the glossy mode. Use SponzaRC.cmd chandra-glossy for the original 2x2 hardware rays and traced reflections.

At 1080p in Sponza on RTX 4080, the GI-1.2 pass averaged 2.545 ms for stock diffuse and 2.589 ms for Chandra diffuse with 7 primary rays per 8 pixels, 12 cm probes and one secondary seed per 2x2 tile. These measurements cover frames 257 through 512 at the stationary Main camera. To reproduce, use the benchmark command below with gi1_disable_specular_materials=true instead of gi1_hh1_reflections=true and add gi1_hh1_rays_per_8=7 for Chandra.

SponzaRC.cmd chandra-fast selects 6x6 rays and C0 glossy. In World-space RC choose Chandra HH1 + glossy, or Off for stock GI-1.2. At 2x2, adjust primary rays per eight pixels and probe width independently. Coarser rates use one primary ray per tile and 6 cm per step. Use Multi Bounce enables one secondary ray per saved hit and recursive lookup. Trace glossy reflections switches from broad C0 lobes to the GI-1 reflection passes.

The primary sequence starts at a hash of the cell key. C0 through C3 store 32, 32, 128 and 512 angular bins. Only display radiance gets the additional world history filter. The directional gather builds a 4x4 field, interpolates at 2x2, then applies the full-resolution shading normal. At grazing angles the gather can use the primary sample in the same tile when the target cell is absent and normals agree. This reduces floor gaps but thin geometry can still lose coverage.

Reproduce with the Release scene_viewer from the Capsaicin directory using
`--width 1920 --height 1080 --start-scene-index 4 --benchmark-mode --benchmark-frames 512 --benchmark-first-frame 257 512 --benchmark-suffix HH2 --render-options gi1_split_hh1=true gi1_use_multibounce=true gi1_hh1_stride=2 gi1_hh1_reflections=true`.
For stock use a different suffix and only gi1_split_hh1=false gi1_use_multibounce=true. Compare the GI-1.2 row, including reflections and resolve. The Main camera is stationary.

## Godot HDDAGI

[SponzaHDDAGI.cmd](SponzaHDDAGI.cmd) starts the diffuse multibounce comparison. Under World-space RC choose Godot HDDAGI, Chandra HH1 + glossy, or Off for GI-1.2. The launcher disables specular materials in all three modes. Run SponzaRC.cmd hddagi-glossy to include voxel reflections. World-space RC is under Experimental. HDDAGI traces probe, shadow and sharp reflection rays through its own voxel hierarchy.

This is a Capsaicin HLSL adaptation of [Godot PR 119869](https://github.com/godotengine/godot/pull/119869) at [da1410fa](https://github.com/OrangeeZ/godot-pineapple/tree/da1410fa3516d08cc31b6e86bd6673b9ce776316/servers/rendering/renderer_rd/shaders/environment). The Godot MIT notice is in hddagi.hlsl. Four 128 by 64 by 128 cascades use 8-cell regions, 4-cell blocks with 64 occupancy bits and one probe at each region corner. Each 8 by 8 octahedral probe cycles through eight cached subpixel samples per direction with a moving average. Per-voxel corner visibility guides both diffuse feedback and final interpolation.

The port uses compute voxelization of Capsaicin triangles, a fixed alpha cutoff, Capsaicin's light sampler, floating-point HDDA and an octahedral diffuse convolution. Camera scrolling updates exposed slabs and clears the ray-hit cache. Geometry changes rebuild all cascades. This differs from Godot's rasterization, fine-grained region versions, inactive-probe scheduler and reflection filtering. The finite voxel grid can miss thin geometry and leak light. At the outer boundary the resolve fades to the environment. The debug views show cascade selection, visibility and camera-ray voxel hits, all through the usual material resolve.

### Fixes

Before these fixes, HDDAGI was far from the path tracer (diffuse only, 900 frames, post effects off). The breakfast room walls were black, with glowing edges and probe-grid lines. Sponza was 0.86 overall and flickered in its shadowed areas. The port now differs from Godot in these ways:

- **Voxelization samples cell centres.** The conservative coverage closed the breakfast window blind into a solid sheet, so no sky entered the room and all its light was leakage. With centre sampling and 10 cm cells, light passes between the slats in stripes, as in the path tracer. At 15 cm the blind still closes, so the presets now use 0.1 m.
- **Every delta light is evaluated for every voxel update,** as Godot does. The port sampled one random light per voxel and frame with Capsaicin's light sampler. That made voxel light change every frame, and its weight also counted the sky as a light at each voxel, on top of the sky the probes already get from ray misses. Area lights still arrive as emissive voxels.
- **Probe visibility, start point and fallback** work as in the SDFGI fix below. The gather and the multibounce feed trace to each probe and give blocked probes zero weight. Near corners the start steps back along the camera ray. When nothing is visible, coarser cascades are tried, and only then Godot's soft weights.

| 0.1 m cells | Before | After |
|---|---|---|
| Breakfast room, mean | 0.28 | 1.60 |
| Breakfast room, lit wall | 0.00 | 0.96 to 1.02 |
| Breakfast room, window side | 0.09 to 0.13 | 2.2 to 3.5 |
| Sponza, mean | 0.86 | 0.99 |
| Sponza, lit wall | 0.50 to 0.54 | 1.12 to 1.24 |
| Sponza flicker, 99th percentile | 8.6% (0.15 m cells) | 2.1% |

Flicker is the mean frame-to-frame change relative to the pixel's brightness over the last 16 frames of a stationary camera. GI costs 2.0 ms in the breakfast room and 2.3 ms in Sponza on an RTX 4080 at 1080p, against 0.9 and 1.1 ms before. The window side of the breakfast room stays too bright: the slats are thinner than a cell, so the field still lets more sky through than the real blind. Legacy SDFGI shares this file and picks up the voxelization and gather changes. It was not a target here and remains far too dark (0.70).

## Godot 4.5 SDFGI

[SponzaSDFGI.cmd](SponzaSDFGI.cmd) launches diffuse SDFGI with multibounce. Use `SponzaRC.cmd sdfgi-glossy` for reflections. In World-space RC select Godot 4.5 SDFGI. For a custom launch set `gi1_sdfgi=true gi1_hdda_cell=0.1 gi1_use_multibounce=true` explicitly. The voxel width option is shared with HDDAGI. The optional `gi1_sdfgi_occlusion` pass defaults off. Voxel GI view selects a debug view (see below).

[godot_sdfgi.hlsl](src/core/src/render_techniques/gi1/godot_sdfgi.hlsl) implements the [Godot 4.5-stable shader algorithms](https://github.com/godotengine/godot/tree/4.5-stable/servers/rendering/renderer_rd/shaders/environment) in HLSL. Four 128³ distance grids use 1.5 vertical scaling and a 17³ probe grid per cascade. The camera scrolls the grids in eight-cell steps. Newly exposed probes inherit the coarser grid's spherical harmonics where available. Each probe integrates eight Vogel directions per frame into 16 coefficients with a 30-frame sliding history. An octahedral atlas stores diffuse and directional lighting. The glossy path adds a separate distance-field march below roughness 0.2.

Capsaicin projects triangles from three axes in compute and selects a representative primitive per voxel. Its material sampling, alpha cutoff, environment, delta lights, exposure and final shading differ from Godot. The field uses seven full-resolution jump flood passes and nearest seeds for light propagation. The port uses ring buffers, half-float lighting, a bounded march and a quarter-rate lighting update after initialization. Geometry changes can trigger full rebuilds. These differences affect thin surfaces, light leakage, convergence and scrolling cost. Stationary timings exclude voxelization and distance-field updates. No pixel parity with an equivalent Godot scene has been established.

### Leak fix

In the breakfast room the stock port was 1.8 to 2.0 times brighter than the path tracer (diffuse only, 900 frames, post effects off). The single-bounce render was inverted: the shaded corner was thousands of times too bright and the window wall nearly black. Probes outside the walls integrated open sky, and the gather took them in with only Godot's soft occlusion weight. The port now departs from Godot in three places:

- **Probe visibility.** The gather traces the distance field from the shaded point to each of the eight probes and gives blocked probes zero weight. A small weight is not enough: when every probe is blocked, normalizing the sum returns the outdoor light at full strength. The probe-to-probe bounce feed uses the same test.
- **Start point.** The trace starts 1.1 cells off the surface, as in Godot. Near a corner that point can sit inside the neighbouring wall. It then steps back along the camera ray until it reaches open space. Following the field gradient instead pushed it out of the room through single-sided walls, which caused bright stripes along the wall corners and the skirting.
- **Fallback.** When no probe of the chosen cascade can see the point, coarser cascades are tried. Only if none can see it does the gather fall back to Godot's soft weights. The cascade blend skips a coarser cascade that sees nothing.
- **Cell size.** The presets use 0.1 m cells. With 0.2 m cells the probe grid is 1.6 m and most probes in the breakfast room sit inside walls or furniture, so the room goes dark (lit wall 0.06 of the path tracer).

The stored distance is also no longer rounded, as in Godot. This made no measurable difference.

### Multibounce

Multibounce added too little light: the breakfast room path tracer triples its light through bounces, while SDFGI added 48%. Two settings were responsible.

- **Probe normalization.** Each probe projects its rays into spherical harmonics with a weight of 16 over the number of rays in its history. A Monte Carlo projection over the sphere needs 4π. Every probe was 16/4π = 1.27 times too bright. Through the bounce loop this multiplied the light by 1.27 × albedo per bounce, above 1 on the white walls of the breakfast room.
- **Bounce feedback.** Godot multiplies the light fed back into the voxels by `bounce_feedback`, 0.5 by default. That hid the excess gain and also discarded half of every real bounce. With the normalization fixed, the port feeds back the full bounce, which is what the path tracer does.

| Diffuse only, 900 frames | Mean | Mean \|log ratio\| | Within 25% |
|---|---|---|---|
| Sponza, before | 1.04 | 0.53 | 33% |
| Sponza, after | 0.98 | 0.43 | 41% |
| Breakfast room, before | 1.17 | 0.40 | 35% |
| Breakfast room, after | 1.59 | 0.50 | 15% |

The ratios compare each pixel, blurred over 15 pixels, against the path tracer. In Sponza the arcade ceilings and the shaded side now match. The breakfast room gets brighter because the extra sky through the blind now bounces fully: single bounce alone is twice the path tracer's single bounce. The earlier 1.17 came from that excess and the halved bounces cancelling each other. The result is identical at 900 and 2500 frames, and flicker is unchanged.

### Debug views

Voxel GI view applies to Godot HDDAGI and Godot SDFGI. The first four views pass through material shading. The rest show their colours unshaded.

- **Lighting:** normal output.
- **Cascade:** green, blue, red and yellow for cascades 0 to 3.
- **Probe visibility:** the occlusion weight of the gather.
- **Voxel hits:** a random colour per voxel hit by the camera ray.
- **Voxel scene, lit:** the camera ray traced through the voxel grid or distance field, showing the stored voxel light. This is what the probes see.
- **Voxel scene, normals:** the same trace, showing the surface normal of the voxel scene, from the field gradient (SDFGI) or the stored voxel normal (HDDAGI).
- **Irradiance only:** the probe gather without albedo.
- **Probes:** the finest cascade's probes as spheres over the irradiance view, each showing its stored light in the direction of the sphere's surface. Dark spheres sit inside geometry or see no light.

Selecting either Godot mode in World-space RC sets the voxel width to 0.1 m.

| Scene, 0.1 m cells | Stock port | Fixed |
|---|---|---|
| Breakfast room, mean | 1.99 | 1.17 |
| Breakfast room, lit wall | 1.27 to 1.47 | 1.08 to 1.35 |
| Breakfast room, shaded corner | 3.2 to 3.4 | 1.1 to 2.2 |
| Sponza, mean | 1.02 | 1.04 |
| Sponza, lit wall | 0.68 to 0.82 | 0.85 to 1.05 |
| Sponza, table area | 0.68 to 0.84 | 0.88 to 1.08 |

The resolve costs about 0.2 to 0.3 ms more on an RTX 4080 at 1080p.

The remaining excess in the breakfast room comes from the window blind. Its slats are 7 cm deep and 9 cm apart. They cover no cell centre at 10 cm cells, so the voxelizer drops them and the field treats the window as open: the window wall and the right of the back wall get more sky than in the path tracer. Tracing the field directly from each surface, with no probes involved, shows the same excess. A conservative voxelizer (any cell the triangle touches) was tried. It turns the blind into a solid sheet and the room drops to 0.21 of the path tracer, so it was not kept. A binary distance field cannot represent a partly open blind at this resolution. Legacy mode is unchanged. Occlusion and glossy modes run with the fix and produce no NaNs.

## Previous SDFGI experiment

Use `SponzaRC.cmd sdfgi-legacy` or select SDFGI (previous). The launcher sets 15 cm voxels.

This HLSL adaptation uses the Godot sdfgi_preprocess.glsl and sdfgi_integrate.glsl algorithms. It shares Capsaicin's voxel capture, material lighting, visibility, scrolling and resolve with the HDDAGI mode. Each dirty cascade rebuilds its full distance field with seven jump flood passes. A linearly sampled distance volume guides sphere tracing, and the final nearest-seed coordinates identify the material at a hit. Probes trace 64 Vogel directions per frame over eight phases, reordered so both hemispheres contribute every frame. Nine real spherical harmonics accumulate in a sliding window and resolve to diffuse and radiance atlases. The light estimate at each resident voxel uses exponential smoothing with a 1/12 update rate after startup. Newly exposed cells discard that lighting history.

This differs from Godot in voxelization, light sampling, occlusion, field storage and update scheduling. Stationary measurements exclude the distance field rebuilds triggered by scrolling or geometry changes. Watch SDFJumpFlood and SDFVoxelize in the profiler when moving. Lighting changes may lag and coarse cells can still leak light.

## Brightness against the path tracer

Compare with post effects off: `bloom_enable=false lens_vignette_enable=false fsr_sharpen_enable=false`. The GI-1 renderer runs bloom and a vignette, the path tracer runs neither, and both end up in dumped images. Bloom alone adds about 0.027 to every pixel above its threshold, which earlier notes mistook for excess GI on the breakfast room's lit wall. Brightness figures in older sections were taken with these effects on.

Multibounce takes several hundred frames to settle in a white room, so use 900 or more. Breakfast room mean luminance relative to the path tracer (1080p, post effects off, 900 frames):

| Mode | Mean | Lit wall (green) |
|---|---|---|
| Split RC before | 0.82 | 0.84 |
| Split RC | 0.95 | 0.93 |
| Split RC, budget and adaptive | 0.90 | 0.88 |
| Split RC, software rays | 1.31 | 1.10 |
| Stock GI-1 | 0.85 | 1.10 |

Two fixes got there. A hit with probe light no longer adds sampled sky light on top, because the probe already holds it. A hit now also reflects the specular share of the probe light with the same split as the final composite. Albedo alone lost that share again at every bounce. Runs of 5,000 and 10,000 frames both level off at 0.975. With `gi1_disable_specular_materials=true`, including the `chandra` preset, the second fix compiles out.

Handing a quarter of the secondary hits on to the next frame, to seed probes no primary ray reaches, was tried and dropped. It overshot in shaded areas (1.35) and was still climbing after 2,500 frames.

Remaining differences: shaded areas in the breakfast room are about 16% too bright and the table top is about 28% too dark. Software rays are still about 30% too bright there. Sponza averages 0.86, and its floor is about a quarter of the path tracer's brightness with specular on, in stock GI-1 as well.

`SponzaRC.cmd <preset> breakfast` opens the breakfast room. All `SponzaRC.cmd` presets start with bloom off. The vignette stays on. Tick **Enable Bloom** in the viewer to bring bloom back.
