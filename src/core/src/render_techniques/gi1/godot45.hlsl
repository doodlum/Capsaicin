/**********************************************************************
Godot Engine 4.5 SDFGI, ported pass by pass to HLSL for GI-1's standalone reference.

Ported from Godot Engine (https://godotengine.org):
  servers/rendering/renderer_rd/shaders/environment/sdfgi_preprocess.glsl
  servers/rendering/renderer_rd/shaders/environment/sdfgi_direct_light.glsl
  servers/rendering/renderer_rd/shaders/environment/sdfgi_integrate.glsl
  servers/rendering/renderer_rd/shaders/environment/gi.glsl
  servers/rendering/renderer_rd/forward_clustered/scene_forward_clustered.glsl (MODE_RENDER_SDF)

Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
********************************************************************/

// Where this differs from Godot, and why:
// - Godot voxelises with the raster pipeline: an orthographic draw along each axis, one pixel a
//   cell, no conservative raster, double sided. Here a compute pass walks the same pixel centres
//   of each triangle and takes the same texture gradients the rasteriser would.
// - Godot aliases R32 textures as E5B9G9R9 (light, probes) and R16 as R4G4B4A4 (occlusion) to
//   filter them. Here the shaders round the values exactly as Godot packs them and keep them in
//   RGBA16F and RGBA8 textures, which filter the same.
// - Capsaicin's lights are in physical units; Godot's light energy is radiance off a white surface
//   (its forward shader multiplies it by pi). Lights enter the voxels divided by pi.
// - Capsaicin's scenes carry the sun in the sky map. As in a Godot scene set up to match, it is a
//   directional light here, and the probes' sky reads leave its disk out.
// - Godot's rays have no step limit; the loops here stop after many steps, which Godot's never
//   reach in practice.

#ifndef GODOT45_HLSL
#define GODOT45_HLSL

#ifdef GODOT45_RASTER
#define G45_GROUPSHARED static // the raster pass draws, it shares nothing
#else
#define G45_GROUPSHARED groupshared
#endif

#define G45_CASCADE_SIZE 128
#define G45_PROBE_AXIS 17
#define G45_PROBE_DIVISOR 16
#define G45_OCT_SIZE 6
#define G45_SH_SIZE 16
#define G45_HISTORY_BITS 10
#define G45_FILL_FLIP 0 // TEMP which way the fill rule's top is
#define G45_OCCLUSION_SIZE 8 // CASCADE_SIZE / PROBE_DIVISOR

struct G45Data
{
    int4   position[4];   // Godot's cascade.position: the cascade's centre, in its cells (y scaled)
    float4 offset[4];     // xyz: world (y scaled) at cell (0,0,0); w: to_cell
    float4 camOffset[4];  // xyz: offset less the y scaled eye, as gi.glsl has it; w: to_probe
    float4 scrollOffset[4]; // cascade offsets as the probe scroll reads them (Godot's UBO of the last frame)
    uint   cascades, historyIndex, historySize, rayCount;
    float  rayBias, yMult, normalBias, bounceFeedback;
    float  energy, skyEnergy, skyLod, useOcclusion;
    uint   triangleCount, debugView, sun, pad0;
    float4 eye;
};
ConstantBuffer<G45Data> g_G45;

// Set for each dispatch, as Godot's push constants.
uint g_G45Cascade;
int4 g_G45Scroll;
int4 g_G45From;
int4 g_G45To;
int4 g_G45ProbeOffset;
int  g_G45StepSize;
uint g_G45HalfSize;
uint g_G45GridSize;
uint g_G45OccIndex;
uint g_G45LightOffset;
uint g_G45LightIncrement;

StructuredBuffer<uint2> g_G45Triangles;

// The render volume of the cascade being voxelised (Godot's render_* textures).
RWTexture3D<uint> g_G45Albedo;          // R16: solid bit and 555 albedo
RWTexture3D<uint> g_G45Emission;        // R32: RGBE8985
RWTexture3D<uint> g_G45EmissionAniso;   // R32: six 5 bit weights
RWTexture3D<uint> g_G45Facing;          // R32: six facing bits
globallycoherent RWTexture3D<unorm float> g_G45RenderOcclusion; // R8: Godot's render_occlusion[8], stacked in z
RWTexture3D<uint4> g_G45JFASrc;
RWTexture3D<uint4> g_G45JFADst;
RWTexture3D<uint4> g_G45JFAHalf;

// The cascade being written.
RWTexture3D<unorm float> g_G45SDFOut;
RWTexture3D<unorm float4> g_G45OcclusionOut; // Godot's occlusion_data as R4G4B4A4: two halves in x, cascades in z
RWStructuredBuffer<uint4> g_G45Cells;        // ProcessVoxel: position, albedo, light, light_aniso
RWStructuredBuffer<uint4> g_G45DispatchData; // x, y, z, total_count
RWTexture3D<float4> g_G45LightOut;
RWTexture3D<unorm float4> g_G45Aniso0Out;
RWTexture3D<unorm float2> g_G45Aniso1Out;

// Every cascade, for reading.
Texture3D<float>  g_G45SDF[4];
Texture3D<float4> g_G45Light[4];
Texture3D<float4> g_G45Aniso0[4];
Texture3D<float2> g_G45Aniso1[4];
Texture3D<float4> g_G45Occlusion;
Texture2DArray<float4> g_G45Probes;     // lightprobe_texture: irradiance layers, then radiance layers
RWTexture2DArray<float4> g_G45ProbesOut;
RWTexture2DArray<int4> g_G45History;    // per cascade, historySize layers each
RWTexture2DArray<int4> g_G45Average;    // a layer each cascade
RWTexture2DArray<int4> g_G45HistoryScroll;
RWTexture2DArray<int4> g_G45AverageScroll;
SamplerState g_G45Sampler;              // linear, clamped
RWStructuredBuffer<float4> g_G45Sun;
Texture2D<float4> g_G45VertexNormal;
uint g_G45Axis;
float4 g_G45Rast; // Godot's camera along the axis, sdf_to_bounds' scale and offset along it, the region's depth
SamplerState g_G45MaterialSampler; // trilinear, repeat: a Godot material texture's default // the interpolated normal, no normal map (comparison views)

static const int3 g45Neighbours[26] = {
    int3(-1, -1, -1), int3(-1, -1, 0), int3(-1, -1, 1), int3(-1, 0, -1), int3(-1, 0, 0), int3(-1, 0, 1),
    int3(-1, 1, -1), int3(-1, 1, 0), int3(-1, 1, 1), int3(0, -1, -1), int3(0, -1, 0), int3(0, -1, 1),
    int3(0, 0, -1), int3(0, 0, 1), int3(0, 1, -1), int3(0, 1, 0), int3(0, 1, 1), int3(1, -1, -1),
    int3(1, -1, 0), int3(1, -1, 1), int3(1, 0, -1), int3(1, 0, 0), int3(1, 0, 1), int3(1, 1, -1),
    int3(1, 1, 0), int3(1, 1, 1)};
static const float3 g45AnisoDir[6] = {float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1),
    float3(-1, 0, 0), float3(0, -1, 0), float3(0, 0, -1)};

bool G45Inside(int3 p, int size) { return all(p >= 0) && all(p < size); }

// RGBE9995 exactly as Godot packs it, and back.
uint G45RGBE(float3 color, out float exps)
{
    const float B = 15.0f, N = 9.0f, LN2 = 0.6931471805599453094172321215f;
    float3 c = clamp(color, 0.0f, 65408.0f);
    float cMax = max(c.r, max(c.g, c.b));
    float expp = max(-B - 1.0f, floor(log(cMax) / LN2)) + 1.0f + B;
    float sMax = floor((cMax / pow(2.0f, expp - B - N)) + 0.5f);
    exps = expp + 1.0f;
    if (0.0f <= sMax && sMax < 512.0f) exps = expp;
    float3 s = floor((c / pow(2.0f, exps - B - N)) + 0.5f);
    return (uint(s.r) & 0x1FF) | ((uint(s.g) & 0x1FF) << 9) | ((uint(s.b) & 0x1FF) << 18) | ((uint(exps) & 0x1F) << 27);
}
float3 G45DecodeRGBE9995(uint v)
{
    float3 s = float3(v & 0x1FF, (v >> 9) & 0x1FF, (v >> 18) & 0x1FF);
    return s * exp2(float(v >> 27) - 15.0f - 9.0f);
}
// The value a texture holding RGBE9995 returns.
float3 G45Quantize9995(float3 color)
{
    float e;
    return G45DecodeRGBE9995(G45RGBE(color, e));
}

//-------------------------------------------------------------------------------------------------
// Voxelisation (scene_forward_clustered.glsl, MODE_RENDER_SDF, drawn as _render_sdfgi draws it).

float3 G45Cells(float3 world, uint c)
{
    return (world * float3(1, g_G45.yMult, 1) - g_G45.offset[c].xyz) * g_G45.offset[c].w;
}

[numthreads(4, 4, 4)]
void G45ClearRender(uint3 p : SV_DispatchThreadID)
{
    g_G45Albedo[p] = 0;
    g_G45Emission[p] = 0;
    g_G45EmissionAniso[p] = 0;
    g_G45Facing[p] = 0;
}

void G45WriteFragment(int3 grid, float3 albedo, float3 normal, float3 emission)
{
    uint albedo16 = 0x1;
    albedo16 |= clamp(uint(albedo.r * 31.0f), 0u, 31u) << 11;
    albedo16 |= clamp(uint(albedo.g * 31.0f), 0u, 31u) << 6;
    albedo16 |= clamp(uint(albedo.b * 31.0f), 0u, 31u) << 1;
    g_G45Albedo[grid] = albedo16;

    uint facing_bits = 0;
    float closest_dist = -1e20f;
    for (uint i = 0; i < 6; i++)
    {
        float d = dot(normal, g45AnisoDir[i]);
        if (d > closest_dist)
        {
            closest_dist = d;
            facing_bits = 1u << i;
        }
    }
    InterlockedOr(g_G45Facing[grid], facing_bits);

    if (length(emission) > 0.001f)
    {
        float lumas[6];
        float3 light_total = 0;
        for (uint j = 0; j < 6; j++)
        {
            float3 light = emission * max(0.0f, dot(normal, g45AnisoDir[j]));
            light_total += light;
            lumas[j] = max(light.r, max(light.g, light.b));
        }
        float luma_total = max(light_total.r, max(light_total.g, light_total.b));
        uint light_aniso = 0;
        for (uint k = 0; k < 6; k++) light_aniso |= min(31u, uint((lumas[k] / luma_total) * 31.0f)) << (k * 5);
        float exps;
        uint rgbe = G45RGBE(light_total, exps);
        uint3 s = uint3(rgbe & 0x1FF, (rgbe >> 9) & 0x1FF, (rgbe >> 18) & 0x1FF);
        uint light_rgbe = (s.r >> 1) | (s.g << 8) | ((s.b >> 1) << 17) | ((uint(exps) & 0x1Fu) << 25);
        g_G45Emission[grid] = light_rgbe;
        g_G45EmissionAniso[grid] = light_aniso;
    }
}

// One thread a triangle and an axis: the fragments an orthographic draw of the region along that
// axis makes, one pixel a cell, sampled at the pixel centres.
// D3D's top-left rule for an edge, given as its direction with the triangle on the edge's left
// (counter-clockwise, y up): the framebuffer's y runs down from the top, the image's up.
bool G45TopLeft(int64_t2 e)
{
    return G45_FILL_FLIP ? (e.y < 0 || (e.y == 0 && e.x > 0)) : (e.y < 0 || (e.y == 0 && e.x < 0));
}

[numthreads(64, 1, 1)]
void G45Voxelize(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint index = (group.z * 65535u + group.x) * 64u + lane;
    if (index >= g_G45.triangleCount) return;
    uint axis = g_G45Axis, right = (axis + 1) % 3, up = (axis + 2) % 3; // one dispatch an axis, in Godot's order
    uint c = g_G45Cascade;
    uint2 ref = g_G45Triangles[index];
    Instance inst = g_InstanceBuffer[ref.x];
    float3x4 tr = g_TransformBuffer[inst.transform_index];
    TriangleNormUV tri = fetchVerticesNormUV(inst, ref.y);
    float3 q0 = G45Cells(transformPoint(tri.v0, tr), c);
    float3 q1 = G45Cells(transformPoint(tri.v1, tr), c);
    float3 q2 = G45Cells(transformPoint(tri.v2, tr), c);
    float3 lo = min(q0, min(q1, q2)), hi = max(q0, max(q1, q2));
    int3 from = g_G45From.xyz, to = g_G45To.xyz;
    if (hi[axis] < float(from[axis]) || lo[axis] >= float(to[axis])) return;
    int x0 = max(from[right], int(ceil(lo[right] - 0.5f)) - 1), x1 = min(to[right] - 1, int(floor(hi[right] - 0.5f)) + 1);
    int y0 = max(from[up], int(ceil(lo[up] - 0.5f)) - 1), y1 = min(to[up] - 1, int(floor(hi[up] - 0.5f)) + 1);
    if (x0 > x1 || y0 > y1) return;
    float2 a = float2(q0[right], q0[up]), b = float2(q1[right], q1[up]), d = float2(q2[right], q2[up]);
    // The rasteriser's coverage: the vertices snapped to 1/256 of a pixel, the pixel centres tested
    // exactly, and a centre on an edge kept only for a top or left edge (the fill rule).
    int64_t2 sa = int64_t2(round(a * 256.0f)), sb = int64_t2(round(b * 256.0f)), sd = int64_t2(round(d * 256.0f));
    int64_t sarea = (sd.x - sb.x) * (sa.y - sb.y) - (sd.y - sb.y) * (sa.x - sb.x);
    if (sarea == 0) return; // edge on: the rasteriser makes no fragments
    int64_t sgn = sarea > 0 ? 1 : -1;
    int64_t2 e0 = (sd - sb) * sgn, e1 = (sa - sd) * sgn, e2 = (sb - sa) * sgn; // edges opposite a, b, d
    bool tl0 = G45TopLeft(e0), tl1 = G45TopLeft(e1), tl2 = G45TopLeft(e2);
    float area = (d.x - b.x) * (a.y - b.y) - (d.y - b.y) * (a.x - b.x);
    float inv = abs(area) > 1e-20f ? 1.0f / area : 0.0f;
    // Barycentric gradients across the pixels, for the texture gradients the rasteriser has.
    float3 dldx = float3(b.y - d.y, d.y - a.y, a.y - b.y) * inv;
    float3 dldy = float3(d.x - b.x, a.x - d.x, b.x - a.x) * inv;
    float2 duvdx = tri.uv0 * dldx.x + tri.uv1 * dldx.y + tri.uv2 * dldx.z;
    float2 duvdy = tri.uv0 * dldy.x + tri.uv1 * dldy.y + tri.uv2 * dldy.z;
    Material mat = g_MaterialBuffer[inst.material_index];
    uint albedoTex = asuint(mat.albedo.w);
    float4 areaEmissivity = emissiveAlphaScaled(mat, 0.0f.xx);
    uint emissiveTex = asuint(areaEmissivity.w);
    bool masked = asuint(mat.normal_alpha_side.w) != 0;
    float3 n0 = transformNormal(tri.n0, tr), n1 = transformNormal(tri.n1, tr), n2 = transformNormal(tri.n2, tr);
    // The depth as Godot's fragment has it: the view z of modelview * vertex, interpolated, then
    // sdf_to_bounds and a truncation, each in Godot's order.
    float4 mrow = float4(tr[axis][0], tr[axis][1], tr[axis][2], tr[axis][3]);
    precise float viewT = mrow.w + -g_G45Rast.x;
    precise float vz0 = tri.v0.x * mrow.x + tri.v0.y * mrow.y + tri.v0.z * mrow.z + viewT;
    precise float vz1 = tri.v1.x * mrow.x + tri.v1.y * mrow.y + tri.v1.z * mrow.z + viewT;
    precise float vz2 = tri.v2.x * mrow.x + tri.v2.y * mrow.y + tri.v2.z * mrow.z + viewT;
    // The facing bits take normal_interp: the vertex normal, before the side check or a normal map.
    for (int y = y0; y <= y1; y++)
    {
        for (int x = x0; x <= x1; x++)
        {
            float2 p = float2(x, y) + 0.5f;
            float3 l;
            l.x = ((d.x - b.x) * (p.y - b.y) - (d.y - b.y) * (p.x - b.x)) * inv;
            l.y = ((a.x - d.x) * (p.y - d.y) - (a.y - d.y) * (p.x - d.x)) * inv;
            l.z = 1.0f - l.x - l.y;
            int64_t2 sp = int64_t2(x, y) * 256 + 128;
            int64_t w0 = sgn * ((sd.x - sb.x) * (sp.y - sb.y) - (sd.y - sb.y) * (sp.x - sb.x));
            int64_t w1 = sgn * ((sa.x - sd.x) * (sp.y - sd.y) - (sa.y - sd.y) * (sp.x - sd.x));
            int64_t w2 = sgn * ((sb.x - sa.x) * (sp.y - sa.y) - (sb.y - sa.y) * (sp.x - sa.x));
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2)) continue;
            precise float vz = vz0 + l.y * (vz1 - vz0) + l.z * (vz2 - vz0);
            precise float localDepth = g_G45Rast.y * vz + g_G45Rast.z;
            if (localDepth < 0.0f || localDepth >= 1.0f) continue; // the near and far planes
            float depth = float(from[axis]) + float(int(localDepth * g_G45Rast.w));
            int3 grid;
            grid[right] = x;
            grid[up] = y;
            grid[axis] = int(floor(depth));
            float2 uv = tri.uv0 * l.x + tri.uv1 * l.y + tri.uv2 * l.z;
            float4 texel = 1.0f;
            if (albedoTex != uint(-1))
                texel = g_TextureMaps[NonUniformResourceIndex(albedoTex)].SampleGrad(g_G45MaterialSampler, uv, duvdx, duvdy);
            if (masked && mat.normal_alpha_side.y * texel.w < 0.5f) continue; // alpha scissor
            float3 albedo = mat.albedo.xyz * texel.xyz;
            float3 emission = areaEmissivity.xyz;
            if (emissiveTex != uint(-1) && any(emission > 0.0f))
                emission *= g_TextureMaps[NonUniformResourceIndex(emissiveTex)].SampleGrad(g_G45MaterialSampler, uv, duvdx, duvdy).xyz;
            float3 normal = normalize(n0 * l.x + n1 * l.y + n2 * l.z);
            if (g_G45.pad0 == 10) albedo = 0.5f; // TEMP grey
            G45WriteFragment(grid, albedo, normal, emission);
        }
    }
}

//-------------------------------------------------------------------------------------------------
// sdfgi_preprocess.glsl

// MODE_SCROLL: the cascade's solid cells from the last update, moved into the render volume.
[numthreads(64, 1, 1)]
void G45Scroll(uint3 id : SV_DispatchThreadID)
{
    uint index = id.x;
    if (index >= g_G45DispatchData[0].w) return;
    uint4 voxel = g_G45Cells[index];
    int3 read_pos = (int3(voxel.xxx) >> int3(0, 7, 14)) & 0x7F;
    int3 write_pos = read_pos + g_G45Scroll.xyz;
    if (!G45Inside(write_pos, int(g_G45GridSize))) return;
    g_G45Albedo[write_pos] = ((voxel.y & 0x7FFF) << 1) | 1;
    g_G45Facing[write_pos] = (voxel.y >> 15) & 0x3F;
    g_G45Emission[write_pos] = voxel.z & 0x3fffffff;
    g_G45EmissionAniso[write_pos] = voxel.w & 0x3fffffff;
}

// The stored occlusion holds Godot's R4G4B4A4 layout: texture i in channel i&3 of half i>>2.
float G45StoredOcclusion(int3 p, uint i)
{
    p.x += (i >> 2) * g_G45GridSize;
    return g_G45OcclusionOut[p][i & 3];
}

// MODE_SCROLL_OCCLUSION
[numthreads(4, 4, 4)]
void G45ScrollOcclusion(uint3 id : SV_DispatchThreadID)
{
    int3 pos = int3(id);
    int3 scroll = g_G45Scroll.xyz;
    if (any(pos >= int(g_G45GridSize) - abs(scroll))) return;
    int3 read_pos = pos + max(0, -scroll);
    int3 write_pos = pos + max(0, scroll);
    read_pos.z += g_G45Cascade * g_G45GridSize;
    for (uint i = 0; i < 8; i++)
    {
        float o = round(G45StoredOcclusion(read_pos, i) * 15.0f) / 15.0f;
        g_G45RenderOcclusion[write_pos + int3(0, 0, i * g_G45GridSize)] = o;
    }
}

// MODE_INITIALIZE_JUMP_FLOOD_HALF
[numthreads(4, 4, 4)]
void G45JFAInitHalf(uint3 id : SV_DispatchThreadID)
{
    int3 pos = int3(id);
    int3 base_pos = pos * 2;
    uint4 closest[8];
    int closest_count = 0;
    for (uint i = 0; i < 8; i++)
    {
        int3 src_pos = base_pos + ((int3(i, i, i) >> int3(0, 1, 2)) & 1);
        uint c = g_G45Albedo[src_pos];
        if (c & 1)
        {
            closest[closest_count] = uint4(uint3(src_pos), 255);
            closest_count++;
        }
    }
    if (closest_count == 0)
        g_G45JFADst[pos] = 0;
    else
    {
        int3 indexv = (pos & 1) * int3(1, 2, 4);
        int index = (indexv.x | indexv.y | indexv.z) % closest_count;
        g_G45JFADst[pos] = closest[index];
    }
}

// MODE_JUMPFLOOD
[numthreads(4, 4, 4)]
void G45JFA(uint3 id : SV_DispatchThreadID)
{
    int3 pos = int3(id);
    float3 posf = float3(pos);
    if (g_G45HalfSize) posf = posf * 2.0f + 0.5f;
    uint4 p = g_G45JFASrc[pos];
    if (!g_G45HalfSize && all(p == uint4(uint3(pos), 255)))
    {
        g_G45JFADst[pos] = p;
        return;
    }
    float p_dist = p.w != 0 ? distance(posf, float3(p.xyz)) : 0.0f;
    for (uint i = 0; i < 26; i++)
    {
        int3 ofs = pos + g45Neighbours[i] * g_G45StepSize;
        if (!G45Inside(ofs, int(g_G45GridSize))) continue;
        uint4 q = g_G45JFASrc[ofs];
        if (q.w == 0) continue;
        float q_dist = distance(posf, float3(q.xyz));
        if (p.w == 0 || q_dist < p_dist)
        {
            p = q;
            p_dist = q_dist;
        }
    }
    g_G45JFADst[pos] = p;
}

// MODE_JUMPFLOOD_OPTIMIZED
#define G45_JF_GROUP 8
G45_GROUPSHARED uint4 g45GroupPositions[(G45_JF_GROUP + 2) * (G45_JF_GROUP + 2) * (G45_JF_GROUP + 2)];
uint G45GroupOffset(int3 p) { return uint(p.z * (G45_JF_GROUP + 2) * (G45_JF_GROUP + 2) + p.y * (G45_JF_GROUP + 2) + p.x); }

[numthreads(G45_JF_GROUP, G45_JF_GROUP, G45_JF_GROUP)]
void G45JFAOptimized(uint3 groupId : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    int step = g_G45StepSize, grid = int(g_G45GridSize);
    int3 group_offset = int3(groupId) % step;
    int3 group_pos = group_offset + (int3(groupId) / step) * (G45_JF_GROUP * step);
    if (all(int3(local) < (G45_JF_GROUP + 2) / 2))
    {
        int3 base_pos = int3(local) * 2;
        for (uint i = 0; i < 8; i++)
        {
            int3 load_pos = base_pos + ((int3(i, i, i) >> int3(0, 1, 2)) & 1);
            int3 load_global_pos = group_pos + (load_pos - 1) * step;
            uint4 q = G45Inside(load_global_pos, grid) ? g_G45JFASrc[load_global_pos] : 0;
            g45GroupPositions[G45GroupOffset(load_pos)] = q;
        }
    }
    int3 global_pos = group_pos + int3(local) * step;
    GroupMemoryBarrierWithGroupSync();
    if (!G45Inside(global_pos, grid)) return;
    int3 local_pos = int3(local) + 1;
    uint4 closest = 0;
    float closest_dist = 0.0f;
    float3 posf = float3(global_pos);
    if (g_G45HalfSize) posf = posf * 2.0f + 0.5f;
    // Godot's offsets run x slowest and z fastest; the first of equal distances stays.
    for (int x = -1; x <= 1; x++)
        for (int y = -1; y <= 1; y++)
            for (int z = -1; z <= 1; z++)
            {
                uint4 point_ = g45GroupPositions[G45GroupOffset(local_pos + int3(x, y, z))];
                if (point_.w == 0) continue;
                float dist = distance(posf, float3(point_.xyz));
                if (closest.w == 0 || dist < closest_dist)
                {
                    closest = point_;
                    closest_dist = dist;
                }
            }
    g_G45JFADst[global_pos] = closest;
}

// MODE_UPSCALE_JUMP_FLOOD
[numthreads(4, 4, 4)]
void G45JFAUpscale(uint3 id : SV_DispatchThreadID)
{
    int3 pos = int3(id);
    uint c = g_G45Albedo[pos];
    uint4 v;
    if (c & 1)
        v = uint4(uint3(pos), 255);
    else
    {
        v = g_G45JFAHalf[pos >> 1];
        float d = length(float3(int3(v.xyz) - pos));
        int3 vbase = int3(v.xyz - (v.xyz & 1));
        for (int i = 0; i < 8; i++)
        {
            int3 bits = (int3(i, i, i) >> int3(0, 1, 2)) & 1;
            int3 p = vbase + bits;
            float d2 = length(float3(p - pos));
            if (d2 < d)
            {
                uint c2 = g_G45Albedo[p];
                if (c2 & 1)
                {
                    v.xyz = uint3(p);
                    d = d2;
                }
            }
        }
    }
    g_G45JFADst[pos] = v;
}

// MODE_OCCLUSION
static const uint2 g45GroupSizeOffset[11] = {uint2(1, 0), uint2(3, 1), uint2(6, 4), uint2(10, 10), uint2(15, 20),
    uint2(21, 35), uint2(28, 56), uint2(36, 84), uint2(42, 120), uint2(46, 162), uint2(48, 208)};
static const uint g45GroupPos[256] = {0,
		65536, 256, 1,
		131072, 65792, 512, 65537, 257, 2,
		196608, 131328, 66048, 768, 131073, 65793, 513, 65538, 258, 3,
		262144, 196864, 131584, 66304, 1024, 196609, 131329, 66049, 769, 131074, 65794, 514, 65539, 259, 4,
		327680, 262400, 197120, 131840, 66560, 1280, 262145, 196865, 131585, 66305, 1025, 196610, 131330, 66050, 770, 131075, 65795, 515, 65540, 260, 5,
		393216, 327936, 262656, 197376, 132096, 66816, 1536, 327681, 262401, 197121, 131841, 66561, 1281, 262146, 196866, 131586, 66306, 1026, 196611, 131331, 66051, 771, 131076, 65796, 516, 65541, 261, 6,
		458752, 393472, 328192, 262912, 197632, 132352, 67072, 1792, 393217, 327937, 262657, 197377, 132097, 66817, 1537, 327682, 262402, 197122, 131842, 66562, 1282, 262147, 196867, 131587, 66307, 1027, 196612, 131332, 66052, 772, 131077, 65797, 517, 65542, 262, 7,
		459008, 393728, 328448, 263168, 197888, 132608, 67328, 458753, 393473, 328193, 262913, 197633, 132353, 67073, 1793, 393218, 327938, 262658, 197378, 132098, 66818, 1538, 327683, 262403, 197123, 131843, 66563, 1283, 262148, 196868, 131588, 66308, 1028, 196613, 131333, 66053, 773, 131078, 65798, 518, 65543, 263,
		459264, 393984, 328704, 263424, 198144, 132864, 459009, 393729, 328449, 263169, 197889, 132609, 67329, 458754, 393474, 328194, 262914, 197634, 132354, 67074, 1794, 393219, 327939, 262659, 197379, 132099, 66819, 1539, 327684, 262404, 197124, 131844, 66564, 1284, 262149, 196869, 131589, 66309, 1029, 196614, 131334, 66054, 774, 131079, 65799, 519,
		459520, 394240, 328960, 263680, 198400, 459265, 393985, 328705, 263425, 198145, 132865, 459010, 393730, 328450, 263170, 197890, 132610, 67330, 458755, 393475, 328195, 262915, 197635, 132355, 67075, 1795, 393220, 327940, 262660, 197380, 132100, 66820, 1540, 327685, 262405, 197125, 131845, 66565, 1285, 262150, 196870, 131590, 66310, 1030, 196615, 131335, 66055, 775};
G45_GROUPSHARED uint g45OcclusionFacing[((G45_OCCLUSION_SIZE * 2) * (G45_OCCLUSION_SIZE * 2) * (G45_OCCLUSION_SIZE * 2)) / 4];

uint G45GetFacing(int3 p_pos)
{
    uint ofs = uint(p_pos.z * G45_OCCLUSION_SIZE * 2 * G45_OCCLUSION_SIZE * 2 + p_pos.y * G45_OCCLUSION_SIZE * 2 + p_pos.x);
    uint v = g45OcclusionFacing[ofs / 4];
    return (v >> ((ofs % 4) * 8)) & 0xFF;
}
float G45OccRead(int3 p) { return g_G45RenderOcclusion[p + int3(0, 0, g_G45OccIndex * g_G45GridSize)]; }
// Godot's render_occlusion is R8: every store rounds to 8 bits, which the propagation inherits.
void G45OccWrite(int3 p, float v) { g_G45RenderOcclusion[p + int3(0, 0, g_G45OccIndex * g_G45GridSize)] = v; }

[numthreads(64, 1, 1)]
void G45Occlusion(uint3 groupId : SV_GroupID, uint invocation_idx : SV_GroupIndex)
{
    int grid = int(g_G45GridSize);
    int3 region = int3(groupId);
    int3 region_offset = -G45_OCCLUSION_SIZE;
    region_offset += region * G45_OCCLUSION_SIZE * 2;
    region_offset += g_G45ProbeOffset.xyz * G45_OCCLUSION_SIZE;
    int3 scroll = g_G45Scroll.xyz;
    if (any(scroll != 0))
    {
        int3 region_offset_to = region_offset + G45_OCCLUSION_SIZE * 2;
        uint3 scroll_mask = uint3(scroll != 0);
        int3 scroll_from = select(scroll < 0, grid + scroll, 0);
        int3 scroll_to = select(scroll > 0, scroll, grid);
        if (all((uint3(region_offset_to <= scroll_from) | uint3(region_offset >= scroll_to)) * scroll_mask == scroll_mask))
            return;
    }
#define G45_OCC_HALF_SIZE (G45_OCCLUSION_SIZE / 2)
    int3 local_ofs = int3(uint3(invocation_idx % G45_OCC_HALF_SIZE, (invocation_idx % (G45_OCC_HALF_SIZE * G45_OCC_HALF_SIZE)) / G45_OCC_HALF_SIZE,
                          invocation_idx / (G45_OCC_HALF_SIZE * G45_OCC_HALF_SIZE))) * 4;
    for (int i = 0; i < 16; i++)
    {
        int3 offset = local_ofs + ((int3(i * 4, i * 4, i * 4) >> int3(0, 2, 4)) & 3);
        uint facing_pack = 0;
        for (int j = 0; j < 4; j++)
        {
            int3 foffset = region_offset + offset + int3(j, 0, 0);
            if (G45Inside(foffset, grid)) facing_pack |= g_G45Facing[foffset] << (j * 8);
        }
        g45OcclusionFacing[(offset.z * (G45_OCCLUSION_SIZE * 2 * G45_OCCLUSION_SIZE * 2) + offset.y * (G45_OCCLUSION_SIZE * 2) + offset.x) / 4] = facing_pack;
    }
    GroupMemoryBarrierWithGroupSync();

#define G45_OCC_STEPS (G45_OCCLUSION_SIZE * 3 - 2)
#define G45_OCC_HALF_STEPS (G45_OCC_STEPS / 2)
    for (int step = 0; step < G45_OCC_STEPS; step++)
    {
        bool shrink = step >= G45_OCC_HALF_STEPS;
        int occ_step = shrink ? G45_OCC_HALF_STEPS - (step - G45_OCC_HALF_STEPS) - 1 : step;
        if (invocation_idx < g45GroupSizeOffset[occ_step].x)
        {
            uint pv = g45GroupPos[g45GroupSizeOffset[occ_step].y + invocation_idx];
            int3 proc_abs = (int3(int(pv), int(pv), int(pv)) >> int3(0, 8, 16)) & 0xFF;
            if (shrink) proc_abs = G45_OCCLUSION_SIZE - proc_abs - 1;
            for (int i = 0; i < 8; i++)
            {
                int3 bits = (int3(i, i, i) >> int3(0, 1, 2)) & 1;
                int3 proc_sign = bits * 2 - 1;
                int3 local_offset = G45_OCCLUSION_SIZE + proc_abs * proc_sign - (1 - bits);
                int3 offset = local_offset + region_offset;
                if (G45Inside(offset, grid))
                {
                    float occ;
                    uint facing = G45GetFacing(local_offset);
                    if (facing != 0)
                        occ = 0.0f;
                    else if (step == 0)
                        occ = 1.0f;
                    else
                    {
                        int3 read_dir = -proc_sign;
                        int3 major_axis;
                        if (proc_abs.x < proc_abs.y)
                            major_axis = proc_abs.z < proc_abs.y ? int3(0, 1, 0) : int3(0, 0, 1);
                        else
                            major_axis = proc_abs.z < proc_abs.x ? int3(1, 0, 0) : int3(0, 0, 1);
                        float avg = 0.0f;
                        occ = 0.0f;
                        int3 read_x = offset + int3(read_dir.x, 0, 0) + (proc_abs.x == 0 ? major_axis * read_dir : 0);
                        int3 read_y = offset + int3(0, read_dir.y, 0) + (proc_abs.y == 0 ? major_axis * read_dir : 0);
                        int3 read_z = offset + int3(0, 0, read_dir.z) + (proc_abs.z == 0 ? major_axis * read_dir : 0);
                        if (G45GetFacing(read_x - region_offset) == 0)
                        {
                            if (G45Inside(read_x, grid)) { occ += G45OccRead(read_x); avg += 1.0f; }
                        }
                        else if (proc_abs.x != 0) avg += 1.0f;
                        if (G45GetFacing(read_y - region_offset) == 0)
                        {
                            if (G45Inside(read_y, grid)) { occ += G45OccRead(read_y); avg += 1.0f; }
                        }
                        else if (proc_abs.y != 0) avg += 1.0f;
                        if (G45GetFacing(read_z - region_offset) == 0)
                        {
                            if (G45Inside(read_z, grid)) { occ += G45OccRead(read_z); avg += 1.0f; }
                        }
                        else if (proc_abs.z != 0) avg += 1.0f;
                        if (avg > 0.0f) occ /= avg;
                    }
                    G45OccWrite(offset, occ);
                }
            }
        }
        DeviceMemoryBarrierWithGroupSync();
    }

    // Bias solid voxels away.
    for (int k = 0; k < 64; k++)
    {
        int3 local_offset = local_ofs + ((int3(k, k, k) >> int3(0, 2, 4)) & 3);
        int3 offset = region_offset + local_offset;
        if (!G45Inside(offset, grid)) continue;
        uint facing = G45GetFacing(local_offset);
        if (facing == 0) continue;
        int3 proc_pos = local_offset - G45_OCCLUSION_SIZE;
        proc_pos += select(proc_pos >= 0, 1, 0);
        float avg = 0.0f, occ = 0.0f;
        int3 read_dir = -sign(proc_pos);
        int3 read_dir_x = int3(read_dir.x, 0, 0), read_dir_y = int3(0, read_dir.y, 0), read_dir_z = int3(0, 0, read_dir.z);
        uint3 facing_pos = (uint3(facing, facing, facing) >> uint3(0, 1, 2)) & 1;
        uint3 facing_neg = (uint3(facing, facing, facing) >> uint3(3, 4, 5)) & 1;
        bool3 read_valid = bool3(select(read_dir > 0, facing_pos, facing_neg));
        int3 reads[7] = {read_dir_x, read_dir_y, read_dir_z, read_dir_y + read_dir_z, read_dir_x + read_dir_z, read_dir_x + read_dir_y, read_dir};
        bool valid[7] = {read_valid.x, read_valid.y, read_valid.z, read_valid.y && read_valid.z, read_valid.x && read_valid.z,
            read_valid.x && read_valid.y, all(read_valid)};
        for (uint r = 0; r < 7; r++)
        {
            if (!valid[r]) continue;
            int3 read_offset = local_offset + reads[r];
            if (G45GetFacing(read_offset) != 0) continue;
            read_offset += region_offset;
            if (G45Inside(read_offset, grid))
            {
                occ += G45OccRead(read_offset);
                avg += 1.0f;
            }
        }
        if (avg > 0.0f) occ /= avg;
        G45OccWrite(offset, occ);
    }

    DeviceMemoryBarrierWithGroupSync();

    for (int m = 0; m < 64; m++)
    {
        int3 local_offset = local_ofs + ((int3(m, m, m) >> int3(0, 2, 4)) & 3);
        int3 offset = region_offset + local_offset;
        if (!G45Inside(offset, grid)) continue;
        if (G45GetFacing(local_offset) != 0) continue;
        int3 proc_pos = local_offset - G45_OCCLUSION_SIZE;
        proc_pos += select(proc_pos >= 0, 1, 0);
        int3 proc_abs = abs(proc_pos);
        int3 read_dir = sign(proc_pos);
        int3 dirs[3] = {int3(read_dir.x, 0, 0), int3(0, read_dir.y, 0), int3(0, 0, read_dir.z)};
        uint3 read_mask = select(read_dir > 0, uint3(8, 16, 32), uint3(1, 2, 4));
        float visible = 0.0f, occlude_total = 0.0f;
        for (uint a = 0; a < 3; a++)
        {
            if (proc_abs[a] >= G45_OCCLUSION_SIZE) continue;
            int3 read_offset = local_offset + dirs[a];
            uint mask = G45GetFacing(read_offset);
            if (mask == 0) continue;
            read_offset += region_offset;
            if (G45Inside(read_offset, grid))
            {
                occlude_total += 1.0f;
                if (mask & read_mask[a]) visible += 1.0f;
            }
        }
        // Near the cartesian plane, test in the opposite direction too.
        read_mask = select(read_dir < 0, uint3(8, 16, 32), uint3(1, 2, 4));
        for (uint b = 0; b < 3; b++)
        {
            if (proc_abs[b] != 1) continue;
            int3 read_offset = local_offset - dirs[b];
            uint mask = G45GetFacing(read_offset);
            if (mask == 0) continue;
            read_offset += region_offset;
            if (G45Inside(read_offset, grid))
            {
                occlude_total += 1.0f;
                if (mask & read_mask[b]) visible += 1.0f;
            }
        }
        if (occlude_total > 0.0f) G45OccWrite(offset, G45OccRead(offset) * (visible / occlude_total));
    }
}

// MODE_STORE
G45_GROUPSHARED uint4 g45StorePositions[4 * 4 * 4];
G45_GROUPSHARED uint g45StorePositionCount;
G45_GROUPSHARED uint g45StoreFromIndex;

[numthreads(4, 4, 4)]
void G45Store(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID)
{
    int3 pos = int3(id);
    int grid = int(g_G45GridSize);
    uint4 p = g_G45JFASrc[pos];
    bool solid = false;
    float d;
    if (all(int3(p.xyz) == pos))
    {
        d = 0.0f;
        solid = true;
    }
    else
        d = 1.0f + length(float3(p.xyz) - float3(pos));
    g_G45SDFOut[pos] = d / 255.0f;

    {
        int3 occ_pos = pos;
        occ_pos.z += g_G45Cascade * grid;
        float4 lo, hi;
        for (uint i = 0; i < 4; i++)
        {
            lo[i] = uint(clamp(g_G45RenderOcclusion[pos + int3(0, 0, i * grid)] * 15.0f, 0.0f, 15.0f)) / 15.0f;
            hi[i] = uint(clamp(g_G45RenderOcclusion[pos + int3(0, 0, (i + 4) * grid)] * 15.0f, 0.0f, 15.0f)) / 15.0f;
        }
        g_G45OcclusionOut[occ_pos] = lo;
        occ_pos.x += grid;
        g_G45OcclusionOut[occ_pos] = hi;
    }

    if (all(local == 0)) g45StorePositionCount = 0;
    GroupMemoryBarrierWithGroupSync();

    if (solid)
    {
        uint index;
        InterlockedAdd(g45StorePositionCount, 1u, index);
        uint4 voxel;
        voxel.x = uint(pos.x | (pos.y << 7) | (pos.z << 14));
        uint bit_index = 0, neighbour_bits = 0;
        for (int i = -1; i <= 1; i++)
            for (int j = -1; j <= 1; j++)
                for (int k = -1; k <= 1; k++)
                {
                    if (i == 0 && j == 0 && k == 0) continue;
                    int3 npos = pos + int3(i, j, k);
                    if (G45Inside(npos, grid) && all(int3(g_G45JFASrc[npos].xyz) == pos)) neighbour_bits |= 1u << bit_index;
                    bit_index++;
                }
        uint rgb = g_G45Albedo[pos];
        uint facing = g_G45Facing[pos];
        voxel.y = rgb >> 1;
        voxel.y |= (facing & 0x3F) << 15;
        voxel.y |= neighbour_bits << 21;
        voxel.x |= (neighbour_bits >> 11) << 21;
        voxel.z = g_G45Emission[pos];
        voxel.w = g_G45EmissionAniso[pos];
        voxel.z |= (neighbour_bits >> 22) << 30;
        voxel.w |= (neighbour_bits >> 24) << 30;
        g45StorePositions[index] = voxel;
    }
    GroupMemoryBarrierWithGroupSync();

    if (all(local == 0) && g45StorePositionCount > 0)
    {
        uint from;
        InterlockedAdd(g_G45DispatchData[0].w, g45StorePositionCount, from);
        g45StoreFromIndex = from;
        uint group_count = (from + g45StorePositionCount - 1) / 64 + 1;
        InterlockedMax(g_G45DispatchData[0].x, group_count);
    }
    GroupMemoryBarrierWithGroupSync();

    uint read_index = local.z * 16 + local.y * 4 + local.x;
    if (read_index < g45StorePositionCount)
    {
        uint capacity, stride;
        g_G45Cells.GetDimensions(capacity, stride);
        uint write_index = g45StoreFromIndex + read_index;
        if (write_index < capacity) g_G45Cells[write_index] = g45StorePositions[read_index];
    }
    if (all(pos == 0))
    {
        g_G45DispatchData[0].y = 1;
        g_G45DispatchData[0].z = 1;
    }
}

// Godot clears these after a store, as they hold the last update's light.
[numthreads(4, 4, 4)]
void G45ClearLight(uint3 p : SV_DispatchThreadID)
{
    g_G45LightOut[p] = 0;
    g_G45Aniso0Out[p] = 0;
    g_G45Aniso1Out[p] = 0;
}

//-------------------------------------------------------------------------------------------------
// sdfgi_direct_light.glsl, MODE_PROCESS_DYNAMIC

float2 G45OctWrap(float2 v) { return (1.0f - abs(v.yx)) * float2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f); }
float2 G45OctEncode(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    n.xy = n.z >= 0.0f ? n.xy : G45OctWrap(n.xy);
    return n.xy * 0.5f + 0.5f;
}

float G45SampleSDF(uint c, float3 uvw)
{
    // Each cascade in its own texture, as Godot's sdf_cascades[] are.
    switch (c)
    {
    case 0: return g_G45SDF[0].SampleLevel(g_G45Sampler, uvw, 0);
    case 1: return g_G45SDF[1].SampleLevel(g_G45Sampler, uvw, 0);
    case 2: return g_G45SDF[2].SampleLevel(g_G45Sampler, uvw, 0);
    default: return g_G45SDF[3].SampleLevel(g_G45Sampler, uvw, 0);
    }
}

// The SDF march Godot's direct light pass makes toward a light, through the coarser cascades.
// Returns the light's attenuation by the field, 0 when hit.
float G45LightMarch(float3 position, float3 direction, float light_distance, uint cascade)
{
    float3 grid_size = float(G45_CASCADE_SIZE);
    float3 pos_to_uvw = 1.0f / grid_size;
    float3 ray_pos = position, ray_dir = direction, inv_dir = 1.0f / ray_dir;
    float cell_size = 1.0f / g_G45.offset[cascade].w;
    ray_pos += sign(direction) * cell_size * 0.48f;
    ray_pos += ray_dir * 0.4f * cell_size;
    for (uint j = cascade; j < g_G45.cascades; j++)
    {
        float3 pos = (ray_pos - g_G45.offset[j].xyz) * g_G45.offset[j].w;
        float local_distance = light_distance * g_G45.offset[j].w;
        if (any(pos < 0.0f) || any(pos >= grid_size)) continue;
        float3 t0 = -pos * inv_dir, t1 = (grid_size - pos) * inv_dir;
        float3 tmax = max(t0, t1);
        float max_advance = min(min(tmax.x, min(tmax.y, tmax.z)), local_distance);
        float advance = 0.0f, occlusion = 1.0f;
        bool hit = false;
        for (uint s = 0; s < 1024 && advance < max_advance; s++)
        {
            float distance = G45SampleSDF(j, (pos + ray_dir * advance) * pos_to_uvw) * 255.0f - 1.0f;
            if (distance < 0.001f)
            {
                hit = true;
                break;
            }
            occlusion = min(occlusion, distance);
            advance += distance;
        }
        if (hit) return 0.0f; // Godot scales by the minimum distance, then drops a hit light
        if (advance >= local_distance) break;
        pos += ray_dir * max_advance;
        pos /= g_G45.offset[j].w;
        pos += g_G45.offset[j].xyz;
        light_distance -= max_advance / g_G45.offset[j].w;
        ray_pos = pos;
    }
    return 1.0f;
}

[numthreads(64, 1, 1)]
void G45DirectLight(uint3 id : SV_DispatchThreadID)
{
    uint cascade = g_G45Cascade;
    uint voxel_index = id.x;
    if (g_G45LightIncrement > 1) voxel_index = voxel_index * g_G45LightIncrement + g_G45LightOffset;
    if (voxel_index >= g_G45DispatchData[0].w) return;
    uint4 voxel = g_G45Cells[voxel_index];
    uint voxel_position = voxel.x;
    int3 positioni = int3((uint3(voxel_position, voxel_position, voxel_position) >> uint3(0, 7, 14)) & 0x7F);
    float3 position = (float3(positioni) + 0.5f) / g_G45.offset[cascade].w + g_G45.offset[cascade].xyz;
    uint voxel_albedo = voxel.y;
    float3 albedo = float3((uint3(voxel_albedo >> 10, voxel_albedo >> 5, voxel_albedo)) & 0x1F) / 31.0f;
    float3 light_accum[6] = {0.0f.xxx, 0.0f.xxx, 0.0f.xxx, 0.0f.xxx, 0.0f.xxx, 0.0f.xxx};
    uint valid_aniso = (voxel_albedo >> 15) & 0x3F;

    if (g_G45.bounceFeedback > 0.001f)
    {
        float3 feedback = g_G45.bounceFeedback < 1.0f ? albedo * g_G45.bounceFeedback : lerp(albedo, 1.0f.xxx, g_G45.bounceFeedback - 1.0f);
        float3 pos = (float3(positioni) + 0.5f) * float(G45_PROBE_AXIS - 1) / float(G45_CASCADE_SIZE);
        int3 probe_base_pos = int3(pos);
        float weight_accum[6] = {0, 0, 0, 0, 0, 0};
        int3 tex_pos = int3(probe_base_pos.xy, int(cascade));
        tex_pos.x += probe_base_pos.z * G45_PROBE_AXIS;
        tex_pos.xy = tex_pos.xy * (G45_OCT_SIZE + 2) + 1;
        float3 base_tex_posf = float3(tex_pos);
        float2 tex_pixel_size = 1.0f / float2((G45_OCT_SIZE + 2) * G45_PROBE_AXIS * G45_PROBE_AXIS, (G45_OCT_SIZE + 2) * G45_PROBE_AXIS);
        float3 probe_uv_offset = float3(G45_OCT_SIZE + 2, G45_OCT_SIZE + 2, (G45_OCT_SIZE + 2) * G45_PROBE_AXIS) * tex_pixel_size.xyx;
        for (uint j = 0; j < 8; j++)
        {
            int3 offset = (int3(j, j, j) >> int3(0, 1, 2)) & 1;
            int3 probe_posi = probe_base_pos + offset;
            float3 probe_pos = float3(probe_posi);
            float3 probe_to_pos = pos - probe_pos;
            float3 probe_dir = normalize(-probe_to_pos);
            float3 trilinear = 1.0f - abs(probe_to_pos);
            for (uint k = 0; k < 6; k++)
            {
                if (!(valid_aniso & (1u << k))) continue;
                float3 n = g45AnisoDir[k];
                float weight = trilinear.x * trilinear.y * trilinear.z * max(0.0f, dot(n, probe_dir));
                if (weight > 0.0f && g_G45.useOcclusion > 0.0f)
                {
                    int3 occ_indexv = abs((g_G45.position[cascade].xyz / (G45_CASCADE_SIZE / G45_PROBE_DIVISOR) + probe_posi) & 1) * int3(1, 2, 4);
                    float4 occ_mask = float4(int4((occ_indexv.x | occ_indexv.y).xxxx) == int4(0, 1, 2, 3));
                    float3 occ_pos = (float3(positioni) + g45AnisoDir[k] + 0.5f) / float(G45_CASCADE_SIZE);
                    occ_pos.z += float(cascade);
                    if (occ_indexv.z != 0) occ_pos.x += 1.0f;
                    occ_pos *= float3(0.5f, 1.0f, 1.0f / float(g_G45.cascades));
                    weight *= dot(g_G45Occlusion.SampleLevel(g_G45Sampler, occ_pos, 0), occ_mask);
                }
                if (weight > 0.0f)
                {
                    float3 tex_posf = base_tex_posf + float3(G45OctEncode(n) * float(G45_OCT_SIZE), 0.0f);
                    tex_posf.xy *= tex_pixel_size;
                    float3 pos_uvw = tex_posf;
                    pos_uvw.xy += float2(offset.xy) * probe_uv_offset.xy;
                    pos_uvw.x += float(offset.z) * probe_uv_offset.z;
                    light_accum[k] += g_G45Probes.SampleLevel(g_G45Sampler, pos_uvw, 0).rgb * weight;
                    weight_accum[k] += weight;
                }
            }
        }
        for (uint k = 0; k < 6; k++)
            if (weight_accum[k] > 0.0f) light_accum[k] = light_accum[k] / weight_accum[k] * feedback;
    }

    {
        uint rgbe = voxel.z;
        float r = float((rgbe & 0xff) << 1), g = float((rgbe >> 8) & 0x1ff), b = float(((rgbe >> 17) & 0xff) << 1);
        float e = float((rgbe >> 25) & 0x1F);
        float3 l = float3(r, g, b) * pow(2.0f, e - 15.0f - 9.0f);
        uint aniso = voxel.w;
        for (uint i = 0; i < 6; i++) light_accum[i] += l * (((aniso >> (i * 5)) & 0x1F) / 31.0f);
    }

    // The lights. Godot's light energy is radiance off a white surface: pi less than irradiance.
    float3 worldPos = position / float3(1, g_G45.yMult, 1);
    for (uint li = 0; li <= getNumberLights(); li++)
    {
        float3 direction, color;
        float light_distance = 1e20f;
        if (li == getNumberLights())
        {
            if (g_G45.pad0 == 9 || g_G45.pad0 == 10) { direction = normalize(float3(0.3f, 1.0f, 0.2f) * float3(1, g_G45.yMult, 1)); color = (64.0f * PI).xxx; } else { // TEMP test sun
            if (!g_G45.sun || g_G45Sun[1].w <= 0.0f) continue;
            direction = normalize(g_G45Sun[0].xyz * float3(1, g_G45.yMult, 1));
            color = g_G45Sun[1].rgb; }
        }
        else
        {
            Light light = getLight(li);
            LightType type = light.get_light_type();
            if (type == kLight_Direction)
            {
                LightDirectional dl = MakeLightDirectional(light);
                direction = normalize(dl.direction * float3(1, g_G45.yMult, 1));
                color = evaluateDirectionalLight(dl);
            }
            else if (type == kLight_Point)
            {
                LightPoint pl = MakeLightPoint(light);
                float3 rel = pl.position * float3(1, g_G45.yMult, 1) - position;
                direction = normalize(rel);
                light_distance = length(rel);
                color = evaluatePointLight(pl, worldPos);
            }
            else if (type == kLight_Spot)
            {
                LightSpot sl = MakeLightSpot(light);
                float3 rel = sl.position * float3(1, g_G45.yMult, 1) - position;
                direction = normalize(rel);
                light_distance = length(rel);
                color = evaluateSpotLight(sl, worldPos);
            }
            else
                continue;
        }
        color *= INV_PI;
        if (all(color <= 0.0f)) continue;
        if (G45LightMarch(position, direction, light_distance, cascade) <= 0.0f) continue;
        float3 light = albedo * color;
        for (uint j = 0; j < 6; j++)
            if (valid_aniso & (1u << j)) light_accum[j] += max(0.0f, dot(g45AnisoDir[j], direction)) * light;
    }

    float lumas[6];
    float3 light_total = 0;
    for (uint i = 0; i < 6; i++)
    {
        light_total += light_accum[i];
        lumas[i] = max(light_accum[i].r, max(light_accum[i].g, light_accum[i].b));
    }
    float luma_total = max(light_total.r, max(light_total.g, light_total.b));
    float3 stored = G45Quantize9995(light_total);
    float4 aniso0 = float4(lumas[0], lumas[1], lumas[2], lumas[3]) / luma_total;
    float2 aniso1 = float2(lumas[4], lumas[5]) / luma_total;
    g_G45Aniso0Out[positioni] = aniso0;
    g_G45Aniso1Out[positioni] = aniso1;
    g_G45LightOut[positioni] = float4(stored, 0);
    uint neighbors = (voxel_albedo >> 21) | ((voxel_position >> 21) << 11) | ((voxel.z >> 30) << 22) | ((voxel.w >> 30) << 24);
    for (uint n = 0; n < 26; n++)
    {
        if (!(neighbors & (1u << n))) continue;
        int3 neighbour_pos = positioni + g45Neighbours[n];
        g_G45LightOut[neighbour_pos] = float4(stored, 0);
        g_G45Aniso0Out[neighbour_pos] = aniso0;
        g_G45Aniso1Out[neighbour_pos] = aniso1;
    }
}

//-------------------------------------------------------------------------------------------------
// The sun, out of the sky map, as the directional light a matching Godot scene would have: the
// brightest texel of its 64 texel mip, its energy above the sky around it, and that sky.

G45_GROUPSHARED float4 g45SunMax[256];
G45_GROUPSHARED float4 g45SunIn[256];
G45_GROUPSHARED float4 g45SunRing[256];

float3 G45CubeDirection(uint face, float2 uv)
{
    float2 c = 2 * uv - 1;
    switch (face)
    {
    case 0: return normalize(float3(1, -c.y, -c.x));
    case 1: return normalize(float3(-1, -c.y, c.x));
    case 2: return normalize(float3(c.x, 1, c.y));
    case 3: return normalize(float3(c.x, -1, -c.y));
    case 4: return normalize(float3(c.x, -c.y, 1));
    default: return normalize(float3(-c.x, -c.y, -1));
    }
}

[numthreads(256, 1, 1)]
void G45SunExtract(uint lane : SV_GroupIndex)
{
    uint width, height, mips;
    g_EnvironmentBuffer.GetDimensions(0, width, height, mips);
    uint mip = width > 64 ? firstbithigh(width / 64) : 0;
    uint size = max(width >> mip, 1u);
    uint count = 6 * size * size;
    float4 best = float4(0, 0, 0, -1);
    for (uint i = lane; i < count; i += 256)
    {
        uint face = i / (size * size), texel = i % (size * size);
        float3 dir = G45CubeDirection(face, (float2(texel % size, texel / size) + 0.5f) / size);
        float lum = luminance(g_EnvironmentBuffer.SampleLevel(g_NearestSampler, dir, mip).rgb);
        if (lum > best.w) best = float4(dir, lum);
    }
    g45SunMax[lane] = best;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128; stride > 0; stride >>= 1)
    {
        if (lane < stride && g45SunMax[lane + stride].w > g45SunMax[lane].w) g45SunMax[lane] = g45SunMax[lane + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    float3 sunDir = g45SunMax[0].xyz;
    float texelAngle = 0.5f * PI / size;
    float cosCone = cos(2.5f * texelAngle), cosRing = cos(5 * texelAngle);
    float4 inside = 0, ring = 0;
    for (uint j = lane; j < count; j += 256)
    {
        uint face = j / (size * size), texel = j % (size * size);
        float2 uv = (float2(texel % size, texel / size) + 0.5f) / size;
        float3 dir = G45CubeDirection(face, uv);
        float c = dot(dir, sunDir);
        if (c < cosRing) continue;
        float2 st = 2 * uv - 1;
        float omega = (4.0f / (size * size)) * pow(1 + dot(st, st), -1.5f);
        float3 radiance = g_EnvironmentBuffer.SampleLevel(g_NearestSampler, dir, mip).rgb;
        if (c >= cosCone) inside += float4(radiance * omega, omega);
        else ring += float4(radiance, 1);
    }
    g45SunIn[lane] = inside;
    g45SunRing[lane] = ring;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride2 = 128; stride2 > 0; stride2 >>= 1)
    {
        if (lane < stride2)
        {
            g45SunIn[lane] += g45SunIn[lane + stride2];
            g45SunRing[lane] += g45SunRing[lane + stride2];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane != 0) return;
    float3 sky = g45SunRing[0].rgb / max(g45SunRing[0].w, 1);
    float3 energy = max(g45SunIn[0].rgb - sky * g45SunIn[0].w, 0);
    bool found = g45SunMax[0].w > 4 * max(luminance(sky), 1e-4f);
    g_G45Sun[0] = float4(sunDir, found ? cosCone : 2);
    g_G45Sun[1] = float4(found ? energy : 0, found ? 1 : 0);
    g_G45Sun[2] = float4(sky, g45SunMax[0].w);
}

// The sky as the probes read it: Godot's sky radiance map at the mip its integrate pass reads,
// without the sun's disk, which is the directional light.
float3 G45Sky(float3 dir)
{
    if (g_G45.sun && g_G45Sun[1].w > 0.0f)
    {
        // The sky is read at the mip the sun was found in; filtering spreads the disk a little.
        float cosWide = cos(acos(saturate(g_G45Sun[0].w)) * 3.0f);
        if (dot(normalize(dir), g_G45Sun[0].xyz) >= cosWide) return g_G45Sun[2].rgb * g_G45.skyEnergy;
    }
    return g_EnvironmentBuffer.SampleLevel(g_TextureSampler, dir, g_G45.skyLod).rgb * g_G45.skyEnergy;
}

//-------------------------------------------------------------------------------------------------
// sdfgi_integrate.glsl

static const float G45_GOLDEN_ANGLE = PI * (3.0f - sqrt(5.0f));

// Godot's vogel_hemisphere and hashf3 in the op order of its compiled integrate shader (DXIL from
// its capture): separate products and sums, the hash's sum from z, the normalisation by division.
#define G45_PRECISE_RAYS 0 // TEMP 1 precise, 0 let the compiler fuse
#if G45_PRECISE_RAYS
#define G45P precise
#else
#define G45P
#endif
float3 G45VogelHemisphere(uint p_index, uint p_count, float p_offset)
{
    G45P float r = sqrt(float(p_index) + 0.5f) / sqrt(float(p_count));
    G45P float theta = float(p_index) * asfloat(0x401998FFu) + p_offset; // GOLDEN_ANGLE
    G45P float a = asfloat(0x3FC90FDBu) * r;                              // PI * 0.5, folded
    float l = sin(a);
    G45P float y = cos(a) * (float(p_index & 1) * 2.0f + -1.0f);
    return float3(l * cos(theta), l * sin(theta), y);
}
float3 G45VogelRay(uint p_index, uint p_count, float p_offset, float y_mult)
{
    G45P float3 v = G45VogelHemisphere(p_index, p_count, p_offset);
    G45P float vy = v.y * y_mult;
    G45P float len = sqrt((v.z * v.z + vy * vy) + v.x * v.x);
    return float3(v.x / len, vy / len, v.z / len);
}
uint3 G45Hash3(uint3 x)
{
    x = ((x >> 16) ^ x) * 0x45d9f3bu;
    x = ((x >> 16) ^ x) * 0x45d9f3bu;
    return (x >> 16) ^ x;
}
float G45Hashf3(float3 co)
{
    G45P float zc = co.z * asfloat(1124672111u); // 137.13451
    G45P float yc = co.y * asfloat(1117550412u); // 78.233
    G45P float xc = co.x * asfloat(1095751225u); // 12.9898
    G45P float d = (zc + yc) + xc;
    return frac(sin(d) * asfloat(1193995916u)); // 43758.5453
}
float3 G45OctDecode(float2 f)
{
    f = f * 2.0f - 1.0f;
    float3 n = float3(f.x, f.y, 1.0f - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += n.x >= 0 ? -t : t;
    n.y += n.y >= 0 ? -t : t;
    return normalize(n);
}
void G45SHBasis(float3 d, out float c[G45_SH_SIZE])
{
    float3 d2 = d * d;
    c[0] = 0.282095f;
    c[1] = 0.488603f * d.y;
    c[2] = 0.488603f * d.z;
    c[3] = 0.488603f * d.x;
    c[4] = 1.092548f * d.x * d.y;
    c[5] = 1.092548f * d.y * d.z;
    c[6] = 0.315392f * (3.0f * d2.z - 1.0f);
    c[7] = 1.092548f * d.x * d.z;
    c[8] = 0.546274f * (d2.x - d2.y);
    c[9] = 0.590043f * d.y * (3.0f * d2.x - d2.y);
    c[10] = 2.890611f * d.y * d.x * d.z;
    c[11] = 0.646360f * d.y * (-1.0f + 5.0f * d2.z);
    c[12] = 0.373176f * (5.0f * d2.z * d.z - 3.0f * d.z);
    c[13] = 0.457045f * d.x * (-1.0f + 5.0f * d2.z);
    c[14] = 1.445305f * (d2.x - d2.y) * d.z;
    c[15] = 0.590043f * d.x * (d2.x - 3.0f * d2.y);
}
int G45HistoryLayer(uint c, uint j) { return int(c * g_G45.historySize + j); }

// MODE_PROCESS
[numthreads(8, 8, 1)]
void G45Integrate(uint3 id : SV_DispatchThreadID)
{
    int2 pos = int2(id.xy);
    if (any(pos >= int2(G45_PROBE_AXIS * G45_PROBE_AXIS, G45_PROBE_AXIS))) return;
    uint cascade = g_G45Cascade;
    float3 grid_size = float(G45_CASCADE_SIZE);
    float probe_cell_size = float(G45_CASCADE_SIZE) / float(G45_PROBE_AXIS - 1) / g_G45.offset[cascade].w;
    int3 probe_cell = int3(pos.x % G45_PROBE_AXIS, pos.y, pos.x / G45_PROBE_AXIS);
    float3 probe_pos = g_G45.offset[cascade].xyz + float3(probe_cell) * probe_cell_size;
    float3 pos_to_uvw = 1.0f / grid_size;
    float3 sh_accum[G45_SH_SIZE];
    for (uint s = 0; s < G45_SH_SIZE; s++) sh_accum[s] = 0;
    int3 world_offset = g_G45.position[cascade].xyz / (G45_CASCADE_SIZE / G45_PROBE_DIVISOR);
    uint3 h3 = G45Hash3(uint3(world_offset + probe_cell));
    float offset = G45Hashf3(float3(h3 & 0xFFFFF));
    uint ray_offset = g_G45.historyIndex, ray_mult = g_G45.historySize;
    uint ray_total = ray_mult * g_G45.rayCount;
    for (uint i = 0; i < g_G45.rayCount; i++)
    {
        float3 ray_dir = G45VogelRay(ray_offset + i * ray_mult, ray_total, offset, g_G45.yMult);
        float3 ray_pos = probe_pos, inv_dir = 1.0f / ray_dir;
        bool hit = false;
        uint hit_cascade = 0;
        float3 abs_ray_dir = abs(ray_dir);
        ray_pos += ray_dir * 1.0f / max(abs_ray_dir.x, max(abs_ray_dir.y, abs_ray_dir.z)) * g_G45.rayBias / g_G45.offset[cascade].w;
        float3 uvw = 0;
        for (uint j = cascade; j < g_G45.cascades; j++)
        {
            float3 p = (ray_pos - g_G45.offset[j].xyz) * g_G45.offset[j].w;
            if (any(p < 0.0f) || any(p >= grid_size)) continue;
            float3 t0 = -p * inv_dir, t1 = (grid_size - p) * inv_dir;
            float3 tmax = max(t0, t1);
            float max_advance = min(tmax.x, min(tmax.y, tmax.z));
            float advance = 0.0f;
            for (uint k = 0; k < 1024 && advance < max_advance; k++)
            {
                uvw = (p + ray_dir * advance) * pos_to_uvw;
                float distance = G45SampleSDF(j, uvw) * 255.0f - 1.0f;
                if (distance < 0.05f)
                {
                    hit = true;
                    break;
                }
                advance += distance;
            }
            if (hit)
            {
                hit_cascade = j;
                break;
            }
            p += ray_dir * max_advance;
            p /= g_G45.offset[j].w;
            p += g_G45.offset[j].xyz;
            ray_pos = p;
        }
        float3 light;
        if (hit)
        {
            const float EPSILON = 0.001f;
            float3 hit_normal = normalize(float3(
                G45SampleSDF(hit_cascade, uvw + float3(EPSILON, 0, 0)) - G45SampleSDF(hit_cascade, uvw - float3(EPSILON, 0, 0)),
                G45SampleSDF(hit_cascade, uvw + float3(0, EPSILON, 0)) - G45SampleSDF(hit_cascade, uvw - float3(0, EPSILON, 0)),
                G45SampleSDF(hit_cascade, uvw + float3(0, 0, EPSILON)) - G45SampleSDF(hit_cascade, uvw - float3(0, 0, EPSILON))));
            float3 hit_light;
            float4 aniso0;
            float2 aniso1;
            switch (hit_cascade)
            {
            case 0: hit_light = g_G45Light[0].SampleLevel(g_G45Sampler, uvw, 0).rgb; aniso0 = g_G45Aniso0[0].SampleLevel(g_G45Sampler, uvw, 0); aniso1 = g_G45Aniso1[0].SampleLevel(g_G45Sampler, uvw, 0); break;
            case 1: hit_light = g_G45Light[1].SampleLevel(g_G45Sampler, uvw, 0).rgb; aniso0 = g_G45Aniso0[1].SampleLevel(g_G45Sampler, uvw, 0); aniso1 = g_G45Aniso1[1].SampleLevel(g_G45Sampler, uvw, 0); break;
            case 2: hit_light = g_G45Light[2].SampleLevel(g_G45Sampler, uvw, 0).rgb; aniso0 = g_G45Aniso0[2].SampleLevel(g_G45Sampler, uvw, 0); aniso1 = g_G45Aniso1[2].SampleLevel(g_G45Sampler, uvw, 0); break;
            default: hit_light = g_G45Light[3].SampleLevel(g_G45Sampler, uvw, 0).rgb; aniso0 = g_G45Aniso0[3].SampleLevel(g_G45Sampler, uvw, 0); aniso1 = g_G45Aniso1[3].SampleLevel(g_G45Sampler, uvw, 0); break;
            }
            float3 hit_aniso0 = aniso0.rgb;
            float3 hit_aniso1 = float3(aniso0.a, aniso1);
            light = hit_light * (dot(max(0.0f, hit_normal * hit_aniso0), 1.0f) + dot(max(0.0f, -hit_normal * hit_aniso1), 1.0f));
        }
        else
            light = G45Sky(ray_dir); // Godot reads the sky along the y scaled ray
        if (g_G45.debugView == 8) light = 1.0f; // test: a uniform white sky, nothing in the way
        float c[G45_SH_SIZE];
        G45SHBasis(ray_dir, c);
        for (uint m = 0; m < G45_SH_SIZE; m++) sh_accum[m] += light * c[m];
    }
    for (uint i2 = 0; i2 < G45_SH_SIZE; i2++)
    {
        int3 prev_pos = int3(pos.x, pos.y * G45_SH_SIZE + i2, G45HistoryLayer(cascade, g_G45.historyIndex));
        float4 value = float4(sh_accum[i2], 1.0f) * 4.0f / float(g_G45.rayCount);
        int4 ivalue = clamp(int4(value * float(1 << G45_HISTORY_BITS)), -32768, 32767);
        int4 prev_value = g_G45History[prev_pos];
        int3 average_pos = int3(prev_pos.xy, cascade);
        int4 average = g_G45Average[average_pos];
        average -= prev_value;
        average += ivalue;
        g_G45History[prev_pos] = ivalue;
        g_G45Average[average_pos] = average;
    }
}

// Godot creates the history, average and probe textures cleared.
[numthreads(8, 8, 1)]
void G45ClearProbes(uint3 id : SV_DispatchThreadID)
{
    uint w, h, n;
    g_G45History.GetDimensions(w, h, n);
    if (all(id < uint3(w, h, n))) g_G45History[id] = 0;
    g_G45Average.GetDimensions(w, h, n);
    if (all(id < uint3(w, h, n))) g_G45Average[id] = 0;
    g_G45ProbesOut.GetDimensions(w, h, n);
    if (all(id < uint3(w, h, n))) g_G45ProbesOut[id] = 0;
}

// MODE_STORE: the SH as octahedral maps, irradiance and radiance, with their borders.
[numthreads(8, 8, 1)]
void G45IntegrateStore(uint3 id : SV_DispatchThreadID)
{
    int2 pos = int2(id.xy);
    if (any(pos >= int2(G45_PROBE_AXIS * G45_PROBE_AXIS, G45_PROBE_AXIS) * G45_OCT_SIZE)) return;
    uint cascade = g_G45Cascade;
    int2 sh_pos = (pos / G45_OCT_SIZE) * int2(1, G45_SH_SIZE);
    int2 oct_pos = (pos / G45_OCT_SIZE) * (G45_OCT_SIZE + 2) + 1;
    int2 local_pos = pos % G45_OCT_SIZE;
    float3 normal = G45OctDecode(float2(local_pos) / float(G45_OCT_SIZE));
    float c[G45_SH_SIZE];
    G45SHBasis(normal, c);
    static const float l_mult[G45_SH_SIZE] = {1.0f, 2.0f / 3.0f, 2.0f / 3.0f, 2.0f / 3.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f,
        0, 0, 0, 0, 0, 0, 0};
    float3 irradiance = 0, radiance = 0;
    for (uint i = 0; i < G45_SH_SIZE; i++)
    {
        int4 average = g_G45Average[int3(sh_pos + int2(0, i), cascade)];
        float4 sh = (float4(average) / float(g_G45.historySize)) / float(1 << G45_HISTORY_BITS);
        float3 m = sh.rgb * c[i] * 4.0f;
        irradiance += m * l_mult[i];
        radiance += m;
    }
    float3 irr = G45Quantize9995(irradiance), rad = G45Quantize9995(radiance);
    int3 texture_pos = int3(oct_pos, cascade);
    int3 none = int3(-2, -2, -2);
    int3 copy_to[4] = {none, none, none, none};
    copy_to[0] = texture_pos + int3(local_pos, 0);
    const int O = G45_OCT_SIZE;
    if (all(local_pos == int2(0, 0)))
    {
        copy_to[1] = texture_pos + int3(O - 1, -1, 0);
        copy_to[2] = texture_pos + int3(-1, O - 1, 0);
        copy_to[3] = texture_pos + int3(O, O, 0);
    }
    else if (all(local_pos == int2(O - 1, 0)))
    {
        copy_to[1] = texture_pos + int3(0, -1, 0);
        copy_to[2] = texture_pos + int3(O, O - 1, 0);
        copy_to[3] = texture_pos + int3(-1, O, 0);
    }
    else if (all(local_pos == int2(0, O - 1)))
    {
        copy_to[1] = texture_pos + int3(-1, 0, 0);
        copy_to[2] = texture_pos + int3(O - 1, O, 0);
        copy_to[3] = texture_pos + int3(O, -1, 0);
    }
    else if (all(local_pos == int2(O - 1, O - 1)))
    {
        copy_to[1] = texture_pos + int3(0, O, 0);
        copy_to[2] = texture_pos + int3(O, 0, 0);
        copy_to[3] = texture_pos + int3(-1, -1, 0);
    }
    else if (local_pos.y == 0)
        copy_to[1] = texture_pos + int3(O - local_pos.x - 1, local_pos.y - 1, 0);
    else if (local_pos.x == 0)
        copy_to[1] = texture_pos + int3(local_pos.x - 1, O - local_pos.y - 1, 0);
    else if (local_pos.y == O - 1)
        copy_to[1] = texture_pos + int3(O - local_pos.x - 1, local_pos.y + 1, 0);
    else if (local_pos.x == O - 1)
        copy_to[1] = texture_pos + int3(local_pos.x + 1, O - local_pos.y - 1, 0);
    for (int k = 0; k < 4; k++)
    {
        if (all(copy_to[k] == none)) continue;
        g_G45ProbesOut[copy_to[k]] = float4(irr, 0);
        g_G45ProbesOut[copy_to[k] + int3(0, 0, int(g_G45.cascades))] = float4(rad, 0);
    }
}

// MODE_SCROLL: move the probes' history with the cascade; new probes take the parent's average.
[numthreads(8, 8, 1)]
void G45IntegrateScroll(uint3 id : SV_DispatchThreadID)
{
    int2 pos = int2(id.xy);
    if (any(pos >= int2(G45_PROBE_AXIS * G45_PROBE_AXIS, G45_PROBE_AXIS))) return;
    uint cascade = g_G45Cascade;
    int3 probe_cell = int3(pos.x % G45_PROBE_AXIS, pos.y, pos.x / G45_PROBE_AXIS);
    int3 read_probe = probe_cell - g_G45Scroll.xyz;
    if (G45Inside(read_probe, G45_PROBE_AXIS))
    {
        int2 tex_pos = read_probe.xy;
        tex_pos.x += read_probe.z * G45_PROBE_AXIS;
        for (uint j = 0; j < g_G45.historySize; j++)
            for (int i = 0; i < G45_SH_SIZE; i++)
                g_G45HistoryScroll[int3(pos.x, pos.y * G45_SH_SIZE + i, j)] = g_G45History[int3(tex_pos.x, tex_pos.y * G45_SH_SIZE + i, G45HistoryLayer(cascade, j))];
        for (int i = 0; i < G45_SH_SIZE; i++)
            g_G45AverageScroll[int3(pos.x, pos.y * G45_SH_SIZE + i, 0)] = g_G45Average[int3(tex_pos.x, tex_pos.y * G45_SH_SIZE + i, cascade)];
    }
    else if (cascade < g_G45.cascades - 1)
    {
        float cell_to_probe = float(G45_CASCADE_SIZE) / float(G45_PROBE_AXIS - 1);
        float probe_cell_size = cell_to_probe / g_G45.scrollOffset[cascade].w;
        float3 probe_pos = g_G45.scrollOffset[cascade].xyz + float3(probe_cell) * probe_cell_size;
        float probe_cell_size_next = cell_to_probe / g_G45.scrollOffset[cascade + 1].w;
        probe_pos -= g_G45.scrollOffset[cascade + 1].xyz;
        probe_pos /= probe_cell_size_next;
        int3 probe_posi = int3(probe_pos);
        float4 average_light[G45_SH_SIZE];
        for (int s = 0; s < G45_SH_SIZE; s++) average_light[s] = 0;
        float total_weight = 0.0f;
        for (int i = 0; i < 8; i++)
        {
            int3 offset = probe_posi + ((int3(i, i, i) >> int3(0, 1, 2)) & 1);
            float3 trilinear = 1.0f - abs(probe_pos - float3(offset));
            float weight = trilinear.x * trilinear.y * trilinear.z;
            int2 tex_pos = offset.xy;
            tex_pos.x += offset.z * G45_PROBE_AXIS;
            for (int j = 0; j < G45_SH_SIZE; j++)
            {
                int4 average = g_G45Average[int3(tex_pos.x, tex_pos.y * G45_SH_SIZE + j, cascade + 1)];
                average_light[j] += (float4(average) / float(g_G45.historySize)) / float(1 << G45_HISTORY_BITS) * weight;
            }
            total_weight += weight;
        }
        if (total_weight > 0.0f) total_weight = 1.0f / total_weight;
        for (int k = 0; k < G45_SH_SIZE; k++)
        {
            int4 ivalue = clamp(int4(average_light[k] * total_weight * float(1 << G45_HISTORY_BITS)), -32768, 32767);
            for (uint j = 0; j < g_G45.historySize; j++) g_G45HistoryScroll[int3(pos.x, pos.y * G45_SH_SIZE + k, j)] = ivalue;
            ivalue *= int(g_G45.historySize);
            g_G45AverageScroll[int3(pos.x, pos.y * G45_SH_SIZE + k, 0)] = ivalue;
        }
    }
    else
    {
        // At the edge of the coarsest cascade, keep what is there.
        for (uint j = 0; j < g_G45.historySize; j++)
            for (int i = 0; i < G45_SH_SIZE; i++)
            {
                int3 dst = int3(pos.x, pos.y * G45_SH_SIZE + i, j);
                g_G45HistoryScroll[dst] = g_G45History[int3(dst.xy, G45HistoryLayer(cascade, j))];
            }
        for (int i = 0; i < G45_SH_SIZE; i++)
        {
            int2 spos = int2(pos.x, pos.y * G45_SH_SIZE + i);
            g_G45AverageScroll[int3(spos, 0)] = g_G45Average[int3(spos, cascade)];
        }
    }
}

// MODE_SCROLL_STORE
[numthreads(8, 8, 1)]
void G45IntegrateScrollStore(uint3 id : SV_DispatchThreadID)
{
    int2 pos = int2(id.xy);
    if (any(pos >= int2(G45_PROBE_AXIS * G45_PROBE_AXIS, G45_PROBE_AXIS))) return;
    uint cascade = g_G45Cascade;
    for (uint j = 0; j < g_G45.historySize; j++)
        for (int i = 0; i < G45_SH_SIZE; i++)
        {
            int2 spos = int2(pos.x, pos.y * G45_SH_SIZE + i);
            g_G45History[int3(spos, G45HistoryLayer(cascade, j))] = g_G45HistoryScroll[int3(spos, j)];
        }
    for (int i = 0; i < G45_SH_SIZE; i++)
    {
        int2 spos = int2(pos.x, pos.y * G45_SH_SIZE + i);
        g_G45Average[int3(spos, cascade)] = g_G45AverageScroll[int3(spos, 0)];
    }
}

//-------------------------------------------------------------------------------------------------
// gi.glsl: sdfgi_process

float3 G45SampleLight(uint c, float3 uvw)
{
    switch (c)
    {
    case 0: return g_G45Light[0].SampleLevel(g_G45Sampler, uvw, 0).rgb;
    case 1: return g_G45Light[1].SampleLevel(g_G45Sampler, uvw, 0).rgb;
    case 2: return g_G45Light[2].SampleLevel(g_G45Sampler, uvw, 0).rgb;
    default: return g_G45Light[3].SampleLevel(g_G45Sampler, uvw, 0).rgb;
    }
}

void G45VoxelGI(uint cascade, float3 cascade_pos, float3 cam_normal, float3 cam_specular_normal, float roughness,
    out float3 diffuse_light, out float3 specular_light)
{
    cascade_pos += cam_normal * g_G45.normalBias;
    float3 base_pos = floor(cascade_pos);
    int3 probe_base_pos = int3(base_pos);
    float4 diffuse_accum = 0;
    float3 specular_accum = 0;
    int3 tex_pos = int3(probe_base_pos.xy, int(cascade));
    tex_pos.x += probe_base_pos.z * G45_PROBE_AXIS;
    tex_pos.xy = tex_pos.xy * (G45_OCT_SIZE + 2) + 1;
    float3 tex_pixel_size = float3(1.0f / ((G45_OCT_SIZE + 2) * G45_PROBE_AXIS * G45_PROBE_AXIS), 1.0f / ((G45_OCT_SIZE + 2) * G45_PROBE_AXIS), 1.0f);
    float3 uv_offset = float3(float(G45_OCT_SIZE + 2) * tex_pixel_size.x, float(G45_OCT_SIZE + 2) * tex_pixel_size.y,
        float((G45_OCT_SIZE + 2) * G45_PROBE_AXIS) * tex_pixel_size.x);
    float3 diffuse_posf = (float3(tex_pos) + float3(G45OctEncode(cam_normal) * float(G45_OCT_SIZE), 0.0f)) * tex_pixel_size;
    float3 specular_posf = (float3(tex_pos) + float3(G45OctEncode(cam_specular_normal) * float(G45_OCT_SIZE), 0.0f)) * tex_pixel_size;
    float probe_to_uvw = 1.0f / float(G45_PROBE_AXIS - 1);
    float cascade_voxel_size = float(G45_CASCADE_SIZE) / float(G45_PROBE_AXIS - 1);
    float occlusion_clamp = (cascade_voxel_size - 0.5f) / cascade_voxel_size;
    for (uint j = 0; j < 8; j++)
    {
        int3 offset = (int3(j, j, j) >> int3(0, 1, 2)) & 1;
        int3 probe_posi = probe_base_pos + offset;
        float3 probe_pos = float3(probe_posi);
        float3 probe_to_pos = cascade_pos - probe_pos;
        float3 probe_dir = normalize(-probe_to_pos);
        float3 trilinear = 1.0f - abs(probe_to_pos);
        float weight = trilinear.x * trilinear.y * trilinear.z * max(0.005f, dot(cam_normal, probe_dir));
        if (g_G45.useOcclusion > 0.0f)
        {
            int3 occ_indexv = abs((g_G45.position[cascade].xyz / (G45_CASCADE_SIZE / G45_PROBE_DIVISOR) + probe_posi) & 1) * int3(1, 2, 4);
            float4 occ_mask = float4(int4((occ_indexv.x | occ_indexv.y).xxxx) == int4(0, 1, 2, 3));
            float3 occ_pos = clamp(cascade_pos, probe_pos - occlusion_clamp, probe_pos + occlusion_clamp) * probe_to_uvw;
            occ_pos.z += float(cascade);
            if (occ_indexv.z != 0) occ_pos.x += 1.0f;
            occ_pos *= float3(0.5f, 1.0f, 1.0f / float(g_G45.cascades));
            float occlusion = dot(g_G45Occlusion.SampleLevel(g_G45Sampler, occ_pos, 0), occ_mask);
            weight *= max(occlusion, 0.01f);
        }
        float3 pos_uvw = diffuse_posf;
        pos_uvw.xy += float2(offset.xy) * uv_offset.xy;
        pos_uvw.x += float(offset.z) * uv_offset.z;
        float3 diffuse = g_G45Probes.SampleLevel(g_G45Sampler, pos_uvw, 0).rgb;
        diffuse_accum += float4(diffuse * weight, weight);
        float3 specular = 0;
        pos_uvw = specular_posf;
        pos_uvw.xy += float2(offset.xy) * uv_offset.xy;
        pos_uvw.x += float(offset.z) * uv_offset.z;
        if (roughness < 0.99f) specular = g_G45Probes.SampleLevel(g_G45Sampler, pos_uvw + float3(0, 0, float(g_G45.cascades)), 0).rgb;
        if (roughness > 0.2f) specular = lerp(specular, g_G45Probes.SampleLevel(g_G45Sampler, pos_uvw, 0).rgb, (roughness - 0.2f) * 1.25f);
        specular_accum += specular * weight;
    }
    if (diffuse_accum.a > 0.0f)
    {
        diffuse_accum.rgb /= diffuse_accum.a;
        specular_accum /= diffuse_accum.a;
    }
    diffuse_light = diffuse_accum.rgb;
    specular_light = specular_accum;
}

// vertex: world position less the eye; all three before the y scale.
void G45Process(float3 vertex, float3 normal, float3 reflection, float roughness, out float4 ambient_light,
    out float4 reflection_light, out uint used_cascade)
{
    float yMult = g_G45.yMult;
    vertex.y *= yMult;
    normal.y *= yMult;
    reflection.y *= yMult;
    normal = normalize(normal);
    reflection = normalize(reflection);
    float3 cam_pos = vertex, cam_normal = normal;
    float3 cascade_probe_size = float(G45_PROBE_AXIS - 1);
    uint cascade = 0xFFFFFFFF;
    float3 cascade_pos = 0;
    for (uint i = 0; i < g_G45.cascades; i++)
    {
        cascade_pos = (cam_pos - g_G45.camOffset[i].xyz) * g_G45.camOffset[i].w;
        if (any(cascade_pos < 0.0f) || any(cascade_pos >= cascade_probe_size)) continue;
        cascade = i;
        break;
    }
    used_cascade = cascade;
    if (cascade >= g_G45.cascades)
    {
        ambient_light = 0;
        reflection_light = 0;
        return;
    }
    ambient_light = float4(0, 0, 0, 1);
    reflection_light = float4(0, 0, 0, 1);
    float3 diffuse, specular;
    G45VoxelGI(cascade, cascade_pos, cam_normal, reflection, roughness, diffuse, specular);
    float blend;
    {
        float blend_from = (float(G45_PROBE_AXIS - 1) / 2.0f) - 2.5f;
        float blend_to = blend_from + 2.0f;
        float3 inner_pos = cam_pos * g_G45.camOffset[cascade].w;
        float len = length(inner_pos);
        inner_pos = abs(normalize(inner_pos));
        len *= max(inner_pos.x, max(inner_pos.y, inner_pos.z));
        blend = len >= blend_from ? smoothstep(blend_from, blend_to, len) : 0.0f;
    }
    if (blend > 0.0f)
    {
        if (cascade == g_G45.cascades - 1)
        {
            ambient_light.a = 1.0f - blend;
            reflection_light.a = 1.0f - blend;
        }
        else
        {
            float3 diffuse2, specular2;
            cascade_pos = (cam_pos - g_G45.camOffset[cascade + 1].xyz) * g_G45.camOffset[cascade + 1].w;
            G45VoxelGI(cascade + 1, cascade_pos, cam_normal, reflection, roughness, diffuse2, specular2);
            diffuse = lerp(diffuse, diffuse2, blend);
            specular = lerp(specular, specular2, blend);
        }
    }
    ambient_light.rgb = diffuse;

    if (roughness < 0.2f)
    {
        float3 grid_size = float(G45_CASCADE_SIZE);
        float3 pos_to_uvw = 1.0f / grid_size;
        float4 light_accum = 0;
        float blend_size = (grid_size.x / float(G45_PROBE_AXIS - 1)) * 0.5f;
        float radius_sizes[4] = {0, 0, 0, 0};
        cascade = 0xFFFF;
        float base_distance = length(cam_pos);
        for (uint i = 0; i < g_G45.cascades; i++)
        {
            radius_sizes[i] = (1.0f / g_G45.offset[i].w) * (grid_size.x * 0.5f - blend_size);
            if (cascade == 0xFFFF && base_distance < radius_sizes[i]) cascade = i;
        }
        cascade = min(cascade, g_G45.cascades - 1);
        float max_distance = radius_sizes[g_G45.cascades - 1];
        float3 ray_pos = cam_pos, ray_dir = reflection;
        {
            float prev_radius = cascade > 0 ? radius_sizes[cascade - 1] : 0.0f;
            float base_blend = (base_distance - prev_radius) / (radius_sizes[cascade] - prev_radius);
            float bias = (1.0f + base_blend) * 1.1f;
            float3 abs_ray_dir = abs(ray_dir);
            ray_pos += (ray_dir * 1.0f / max(abs_ray_dir.x, max(abs_ray_dir.y, abs_ray_dir.z)) + cam_normal * 1.4f) * bias / g_G45.offset[cascade].w;
        }
        float softness = 0.2f + min(1.0f, roughness * 5.0f) * 4.0f;
        uint i = 0;
        bool found = false;
        for (uint guard = 0; guard < 4096; guard++)
        {
            if (length(ray_pos) >= max_distance || light_accum.a > 0.99f) break;
            if (!found && i >= cascade && length(ray_pos) < radius_sizes[i])
            {
                uint next_i = min(i + 1, g_G45.cascades - 1);
                cascade = max(i, cascade);
                float3 pos = (ray_pos - g_G45.camOffset[i].xyz) * g_G45.offset[i].w * pos_to_uvw;
                float fdistance = G45SampleSDF(i, pos) * 255.0f - 1.1f;
                float4 hit_light = 0;
                if (fdistance < softness)
                {
                    hit_light.rgb = G45SampleLight(i, pos) * 0.5f;
                    hit_light.a = saturate(1.0f - (fdistance / softness));
                    hit_light.rgb *= hit_light.a;
                }
                fdistance /= g_G45.offset[i].w;
                if (i < (g_G45.cascades - 1))
                {
                    pos = (ray_pos - g_G45.camOffset[next_i].xyz) * g_G45.offset[next_i].w * pos_to_uvw;
                    float fdistance2 = G45SampleSDF(next_i, pos) * 255.0f - 1.1f;
                    float4 hit_light2 = 0;
                    if (fdistance2 < softness)
                    {
                        hit_light2.rgb = G45SampleLight(next_i, pos) * 0.5f;
                        hit_light2.a = saturate(1.0f - (fdistance2 / softness));
                        hit_light2.rgb *= hit_light2.a;
                    }
                    float prev_radius = i == 0 ? 0.0f : radius_sizes[max(0, int(i) - 1)];
                    float blend2 = saturate((length(ray_pos) - prev_radius) / (radius_sizes[i] - prev_radius));
                    fdistance2 /= g_G45.offset[next_i].w;
                    hit_light = lerp(hit_light, hit_light2, blend2);
                    fdistance = lerp(fdistance, fdistance2, blend2);
                }
                light_accum += hit_light;
                ray_pos += ray_dir * fdistance;
                found = true;
            }
            i++;
            if (i == g_G45.cascades)
            {
                i = 0;
                found = false;
            }
        }
        float3 light = light_accum.rgb / max(light_accum.a, 0.00001f);
        float alpha = min(1.0f, light_accum.a);
        float b = min(1.0f, roughness * 5.0f);
        float sa = 1.0f - b;
        reflection_light.a = alpha * sa + b;
        specular = reflection_light.a == 0.0f ? 0.0f.xxx : (light * alpha * sa + specular * b) / reflection_light.a;
    }
    reflection_light.rgb = specular;
    ambient_light.rgb *= g_G45.energy;
    reflection_light.rgb *= g_G45.energy;
}

// The GI pass at each pixel, then Godot's forward shader's mix with the sky ambient and the sky
// reflection by the two alphas. The irradiance buffer takes irradiance: pi times Godot's ambient.
// Debug only: the radiance a ray sees through the field, as the integrate pass shades it.
float3 G45TraceField(float3 ray_pos, float3 ray_dir, uint cascade)
{
    float3 grid_size = float(G45_CASCADE_SIZE), pos_to_uvw = 1.0f / grid_size, inv_dir = 1.0f / ray_dir;
    float3 uvw = 0;
    for (uint j = cascade; j < g_G45.cascades; j++)
    {
        float3 p = (ray_pos - g_G45.offset[j].xyz) * g_G45.offset[j].w;
        if (any(p < 0.0f) || any(p >= grid_size)) continue;
        float3 t0 = -p * inv_dir, t1 = (grid_size - p) * inv_dir, tmax = max(t0, t1);
        float max_advance = min(tmax.x, min(tmax.y, tmax.z)), advance = 0.0f;
        for (uint k = 0; k < 1024 && advance < max_advance; k++)
        {
            uvw = (p + ray_dir * advance) * pos_to_uvw;
            float distance = G45SampleSDF(j, uvw) * 255.0f - 1.0f;
            if (distance < 0.05f)
            {
                const float E = 0.001f;
                float3 n = normalize(float3(G45SampleSDF(j, uvw + float3(E, 0, 0)) - G45SampleSDF(j, uvw - float3(E, 0, 0)),
                    G45SampleSDF(j, uvw + float3(0, E, 0)) - G45SampleSDF(j, uvw - float3(0, E, 0)),
                    G45SampleSDF(j, uvw + float3(0, 0, E)) - G45SampleSDF(j, uvw - float3(0, 0, E))));
                float3 l;
                float4 a0;
                float2 a1;
                switch (j)
                {
                case 0: l = g_G45Light[0].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[0].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[0].SampleLevel(g_G45Sampler, uvw, 0); break;
                case 1: l = g_G45Light[1].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[1].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[1].SampleLevel(g_G45Sampler, uvw, 0); break;
                case 2: l = g_G45Light[2].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[2].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[2].SampleLevel(g_G45Sampler, uvw, 0); break;
                default: l = g_G45Light[3].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[3].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[3].SampleLevel(g_G45Sampler, uvw, 0); break;
                }
                return l * (dot(max(0.0f, n * a0.rgb), 1.0f) + dot(max(0.0f, -n * float3(a0.a, a1)), 1.0f));
            }
            advance += distance;
        }
        p += ray_dir * max_advance;
        ray_pos = p / g_G45.offset[j].w + g_G45.offset[j].xyz;
    }
    return G45Sky(ray_dir);
}

[numthreads(8, 8, 1)]
void G45Resolve(uint2 p : SV_DispatchThreadID)
{
    if (any(p >= g_BufferDimensions)) return;
    if (!any(g_GeometryNormalBuffer[p].xyz))
    {
        g_IrradianceBuffer[p] = 0;
        g_ReflectionBuffer[p] = 0;
        return;
    }
    float3 world = transformPointProjection((p + 0.5f) / g_BufferDimensions, g_DepthBuffer[p].x, g_ViewProjectionInverse);
    float3 normal = normalize(2 * (g_G45.debugView == 11 ? g_G45VertexNormal[p].xyz : g_ShadingNormalBuffer[p].xyz) - 1);
    float3 view = normalize(world - g_Eye);
    float3 reflection = normalize(reflect(view, normal));
    if (g_G45.debugView == 12)
    {
        g_IrradianceBuffer[p] = float4(normal, 2); // the shading normal, world space, raw
        g_ReflectionBuffer[p] = 0;
        return;
    }
    float roughness = (g_G45.debugView == 10 || g_G45.debugView == 11) ? 1.0f : g_RoughnessBuffer[p].x;
    float4 ambient, refl;
    uint cascade;
    G45Process(world - g_Eye, normal, reflection, roughness, ambient, refl, cascade);
    if (g_G45.debugView == 10 || g_G45.debugView == 11)
    {
        // Godot's GI buffer debug view, before its sRGB encode: ambient + reflection, raw.
        g_IrradianceBuffer[p] = float4(ambient.rgb + refl.rgb, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    // Godot's sky ambient and reflection, where the cascades leave off.
    float3 skyAmbient = g_EnvironmentBuffer.SampleLevel(g_TextureSampler, normal, 6).rgb;
    float3 skyReflection = g_EnvironmentBuffer.SampleLevel(g_TextureSampler, reflection, roughness * 6).rgb;
    float3 diffuse = lerp(skyAmbient, ambient.rgb, ambient.a);
    float3 specular = lerp(skyReflection, refl.rgb, refl.a);
    if (g_G45.debugView == 1)
        diffuse = cascade == 0 ? float3(0, 1, 0) : cascade == 1 ? float3(0, 0, 1) : cascade == 2 ? float3(1, 0, 0) : cascade == 3 ? float3(1, 1, 0) : 0;
    if (g_G45.debugView == 14)
    {
        // Godot's SDFGI probe debug draw (sdfgi_debug_probes.glsl): cascade 0's probes as spheres of
        // radius 0.2, each shaded with its irradiance toward the sphere normal. Ray cast here.
        float3 ys = float3(1, g_G45.yMult, 1);
        float3 d = normalize(world - g_Eye);
        float best = length(world - g_Eye);
        float spacing = float(G45_CASCADE_SIZE) / float(G45_PROBE_AXIS - 1) / g_G45.offset[0].w;
        int3 bestCell = -1;
        float3 bestN = 0;
        for (float t = 0.0f; t < best + 0.2f; t += 0.05f)
        {
            int3 c = int3(round(((g_Eye + d * t) * ys - g_G45.offset[0].xyz) / spacing));
            if (any(c < 0) || any(c >= G45_PROBE_AXIS)) continue;
            float3 centre = (g_G45.offset[0].xyz + float3(c) * spacing) / ys;
            float3 oc = g_Eye - centre;
            float b2 = dot(oc, d), cc = dot(oc, oc) - 0.04f, h = b2 * b2 - cc;
            if (h < 0.0f) continue;
            float t0 = -b2 - sqrt(h);
            if (t0 > 0.0f && t0 < best)
            {
                best = t0;
                bestCell = c;
                bestN = normalize(g_Eye + d * t0 - centre);
            }
        }
        float3 light = 0;
        if (bestCell.x >= 0)
        {
            int2 tex_pos = int2(bestCell.x + G45_PROBE_AXIS * bestCell.z, bestCell.y);
            float3 tex_posf = float3(float2(tex_pos * (G45_OCT_SIZE + 2) + 1) + G45OctEncode(bestN) * float(G45_OCT_SIZE), 0.0f);
            tex_posf.xy /= float2(G45_PROBE_AXIS * G45_PROBE_AXIS * (G45_OCT_SIZE + 2), G45_PROBE_AXIS * (G45_OCT_SIZE + 2));
            light = g_G45Probes.SampleLevel(g_G45Sampler, tex_posf, 0).rgb;
        }
        g_IrradianceBuffer[p] = float4(light, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 13)
    {
        // Godot's own SDFGI debug draw (sdfgi_debug.glsl): march from the eye, show the hit's light.
        float3 ys = float3(1, g_G45.yMult, 1);
        float3 ray_dir = normalize(normalize(world - g_Eye) * ys);
        float3 ray_pos = g_Eye * ys;
        float3 inv_dir = 1.0f / ray_dir;
        float3 light = 0;
        for (uint i = 0; i < g_G45.cascades; i++)
        {
            float3 off = g_G45.offset[i].xyz;
            float3 pos = (ray_pos - off) * g_G45.offset[i].w;
            float3 t0 = -pos * inv_dir, t1 = (float(G45_CASCADE_SIZE) - pos) * inv_dir, tmax = max(t0, t1);
            float max_advance = min(tmax.x, min(tmax.y, tmax.z)), advance = 0;
            float3 uvw = 0;
            bool hit = false;
            for (uint k = 0; k < 2048 && advance < max_advance; k++)
            {
                uvw = (pos + ray_dir * advance) / float(G45_CASCADE_SIZE);
                float distance = G45SampleSDF(i, uvw) * 255.0f - 1.7f;
                if (distance < 0.001f) { hit = true; break; }
                advance += distance;
            }
            if (!hit)
            {
                pos += ray_dir * min(advance, max_advance);
                ray_pos = pos / g_G45.offset[i].w + off;
                continue;
            }
            const float E = 0.001f;
            float3 n = normalize(float3(G45SampleSDF(i, uvw + float3(E, 0, 0)) - G45SampleSDF(i, uvw - float3(E, 0, 0)),
                G45SampleSDF(i, uvw + float3(0, E, 0)) - G45SampleSDF(i, uvw - float3(0, E, 0)),
                G45SampleSDF(i, uvw + float3(0, 0, E)) - G45SampleSDF(i, uvw - float3(0, 0, E))));
            float4 a0;
            float2 a1;
            float3 l;
            switch (i)
            {
            case 0: l = g_G45Light[0].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[0].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[0].SampleLevel(g_G45Sampler, uvw, 0); break;
            case 1: l = g_G45Light[1].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[1].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[1].SampleLevel(g_G45Sampler, uvw, 0); break;
            case 2: l = g_G45Light[2].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[2].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[2].SampleLevel(g_G45Sampler, uvw, 0); break;
            default: l = g_G45Light[3].SampleLevel(g_G45Sampler, uvw, 0).rgb; a0 = g_G45Aniso0[3].SampleLevel(g_G45Sampler, uvw, 0); a1 = g_G45Aniso1[3].SampleLevel(g_G45Sampler, uvw, 0); break;
            }
            light = l * (dot(max(0.0f, n * a0.rgb), 1.0f) + dot(max(0.0f, -n * float3(a0.a, a1)), 1.0f));
            break;
        }
        g_IrradianceBuffer[p] = float4(light, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 9)
    {
        // The field against the raster: march the eye ray through the cascades as view 2 does and
        // report (hit distance - raster distance) in cascade 0 cells, and the cascade that hit.
        float3 ys = float3(1, g_G45.yMult, 1);
        float3 dir = normalize((world - g_Eye) * ys);
        float rasterDist = length((world - g_Eye) * ys);
        float3 pos = 0, travelled = 0;
        float total = 0;
        for (uint c = 0; c < g_G45.cascades; c++)
        {
            float3 q = (pos - g_G45.camOffset[c].xyz) * g_G45.offset[c].w;
            if (any(q < 0.0f) || any(q >= float(G45_CASCADE_SIZE))) continue;
            float3 inv = 1.0f / dir, t0 = -q * inv, t1 = (float(G45_CASCADE_SIZE) - q) * inv, tm = max(t0, t1);
            float maxAdvance = min(tm.x, min(tm.y, tm.z)), advance = 0;
            for (uint s = 0; s < 512 && advance < maxAdvance; s++)
            {
                float dist = G45SampleSDF(c, (q + dir * advance) / float(G45_CASCADE_SIZE)) * 255.0f - 1.0f;
                if (dist < 0.05f)
                {
                    float hitDist = total + advance / g_G45.offset[c].w;
                    g_IrradianceBuffer[p] = float4((hitDist - rasterDist) * g_G45.offset[0].w, float(c), 1, 2);
                    g_ReflectionBuffer[p] = 0;
                    return;
                }
                advance += dist;
            }
            total += maxAdvance / g_G45.offset[c].w;
            pos = (q + dir * maxAdvance) / g_G45.offset[c].w + g_G45.camOffset[c].xyz;
        }
        g_IrradianceBuffer[p] = float4(0, 0, 0, 2); // no hit
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 2 || g_G45.debugView == 3)
    {
        // The field as the probes see it: march from the eye, show the hit's light or its normal.
        float3 dir = normalize(world - g_Eye) * float3(1, g_G45.yMult, 1);
        dir = normalize(dir);
        float3 pos = 0;
        diffuse = 0;
        for (uint c = 0; c < g_G45.cascades; c++)
        {
            float3 q = (pos - g_G45.camOffset[c].xyz) * g_G45.offset[c].w;
            if (any(q < 0.0f) || any(q >= float(G45_CASCADE_SIZE))) continue;
            float3 inv = 1.0f / dir, t0 = -q * inv, t1 = (float(G45_CASCADE_SIZE) - q) * inv, tm = max(t0, t1);
            float maxAdvance = min(tm.x, min(tm.y, tm.z)), advance = 0;
            bool hit = false;
            float3 uvw = 0;
            for (uint s = 0; s < 512 && advance < maxAdvance; s++)
            {
                uvw = (q + dir * advance) / float(G45_CASCADE_SIZE);
                float dist = G45SampleSDF(c, uvw) * 255.0f - 1.0f;
                if (dist < 0.05f) { hit = true; break; }
                advance += dist;
            }
            if (hit)
            {
                const float E = 0.001f;
                float3 n = normalize(float3(G45SampleSDF(c, uvw + float3(E, 0, 0)) - G45SampleSDF(c, uvw - float3(E, 0, 0)),
                    G45SampleSDF(c, uvw + float3(0, E, 0)) - G45SampleSDF(c, uvw - float3(0, E, 0)),
                    G45SampleSDF(c, uvw + float3(0, 0, E)) - G45SampleSDF(c, uvw - float3(0, 0, E))));
                diffuse = g_G45.debugView == 2 ? G45SampleLight(c, uvw) : 0.5f + 0.5f * n;
                g_IrradianceBuffer[p] = float4(diffuse, 2);
                g_ReflectionBuffer[p] = 0;
                return;
            }
            pos = (q + dir * maxAdvance) / g_G45.offset[c].w + g_G45.camOffset[c].xyz;
        }
        g_IrradianceBuffer[p] = float4(0, 0, 0, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 7)
    {
        // Brute force: 256 cosine rays from the pixel through the field, irradiance as view 4's.
        float3 ys = float3(1, g_G45.yMult, 1);
        float3 start = world * ys + normal * ys * (2.0f / g_G45.offset[0].w);
        uint c0 = 0;
        for (; c0 < g_G45.cascades; c0++)
        {
            float3 q = (start - g_G45.offset[c0].xyz) * g_G45.offset[c0].w;
            if (all(q >= 1.0f) && all(q < float(G45_CASCADE_SIZE) - 1.0f)) break;
        }
        float3 t, b;
        if (abs(normal.y) < 0.99f) t = normalize(cross(normal, float3(0, 1, 0))); else t = normalize(cross(normal, float3(1, 0, 0)));
        b = cross(normal, t);
        float3 sum = 0;
        for (uint r = 0; r < 256; r++)
        {
            float2 u = float2((r + 0.5f) / 256.0f, frac(r * 0.618034f + 0.5f * G45Hashf3(float3(p, 0))));
            float sr = sqrt(u.x), phi = 2 * PI * u.y;
            float3 d = normalize(t * sr * cos(phi) + b * sr * sin(phi) + normal * sqrt(1 - u.x));
            sum += G45TraceField(start, normalize(d * ys), min(c0, g_G45.cascades - 1));
        }
        g_IrradianceBuffer[p] = float4(PI * sum / 256.0f, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 6)
    {
        // The extracted sun: top third direction, middle energy (x1e-3) and found, bottom sky.
        uint band = min(3 * p.y / max(g_BufferDimensions.y, 1u), 2u);
        float4 v = g_G45Sun[band];
        g_IrradianceBuffer[p] = float4(band == 0 ? v.xyz * 0.5f + 0.5f : (band == 1 ? float3(v.xy * 1e-3f, v.w) : v.xyz), 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 8)
    {
        g_IrradianceBuffer[p] = float4(ambient.g, normal.xz * 0.5f + 0.5f, 2); // raw ambient, the normal's x and z
        g_ReflectionBuffer[p] = 0;
        return;
    }
    if (g_G45.debugView == 4 || g_G45.debugView == 5)
    {
        // Raw: 4 the irradiance (Godot's ambient times pi), 5 the reflection.
        g_IrradianceBuffer[p] = float4(g_G45.debugView == 4 ? PI * diffuse : specular, 2);
        g_ReflectionBuffer[p] = 0;
        return;
    }
    g_IrradianceBuffer[p] = float4(PI * diffuse, 1);
    g_ReflectionBuffer[p] = float4(specular, 1);
}

#endif // GODOT45_HLSL
