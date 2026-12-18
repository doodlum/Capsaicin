/* Derived from Godot 4.5-stable SDFGI (renderer_rd/shaders/environment and environment/gi.cpp)
Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

// The cascaded distance field of Godot SDFGI and its ray march. Shared by the SDFGI resolve and
// by GI-1's software tracer, which builds only the field.
#ifndef SDF_FIELD_HLSL
#define SDF_FIELD_HLSL
struct HDParams
{
    uint count,dirty,frame,debugView;
    float4 cell;
    float4 shift[4], center[4];
};
ConstantBuffer<HDParams> g_HD;
#define g_HDCount g_HD.count
#define g_HDDirty g_HD.dirty
#define g_HDFrame g_HD.frame
#define g_HDDebug g_HD.debugView
#define g_HDCell g_HD.cell.x
RWStructuredBuffer<uint2> g_HDLighting;
StructuredBuffer<uint2> g_HDTriangles;
RWStructuredBuffer<uint> g_HDVoxels, g_HDRegions, g_HDVisibility, g_HDCache;
RWStructuredBuffer<uint2> g_HDBlocks, g_HDHistory, g_HDKeys;
RWStructuredBuffer<float4> g_HDSum;
RWTexture2D<float4> g_HDWriteDiffuse, g_HDWriteSpecular;
Texture2D<float4> g_HDDiffuse, g_HDSpecular;

static const int3 hdSize=int3(128,128,128),hdDim=int3(17,17,17);
static const float3 yScale=float3(1,1.5f,1);
float HDStep(uint c) { return g_HDCell*(1u<<c); }
int3 HDOrigin(uint c) { return int3(g_HD.center[c].xyz)-8; }
// Each cascade scrolls by whole 8-cell regions. Only exposed slabs
// need new voxel data and occlusion. Unchanged world cells keep their slot.
int3 HDShift(uint c)
{
    return 8*int3(g_HD.shift[c].xyz);
}
bool HDExposed(uint3 v,uint c)
{
    int3 old=int3(v)+HDShift(c);
    return any(old<0)||any(old>=hdSize);
}
uint3 HDWrapCell(uint3 p,uint c) { return uint3(int3(p)+HDOrigin(c)*8)&uint3(hdSize-1); }
uint HDIndex(uint3 p,uint c) { p=HDWrapCell(p,c); return p.x+128*(p.y+128*(p.z+128*c)); }
StructuredBuffer<uint> g_SDFSrc, g_SDFNearest;
RWStructuredBuffer<uint> g_SDFDst;
RWTexture3D<float> g_SDFWrite;
Texture3D<float> g_SDFField;
uint g_SDFStride;
uint SDFIndex(uint3 v) { return v.x+128*(v.y+128*v.z); }
int3 SDFUnpack(uint seed)
{
    return int3(seed&127,(seed>>7)&127,(seed>>14)&127);
}
bool InGrid(int3 v) { return all(v>=0)&&all(v<128); }
float Field(float3 p,uint c)
{
    float3 uv=clamp(p,0.5f,127.5f);
    uv.z+=128*c;
    return g_SDFField.SampleLevel(g_LinearSampler,uv/float3(128,128,512),0);
}
bool TraceField(float3 origin,float3 dir,uint first,float limit,float epsilon,
    out float3 hit,out uint cascade,out float visibility)
{
    float3 inv=(2*step(0,dir)-1)/max(abs(dir),1e-7f);
    float t=0;
    hit=0; cascade=first; visibility=1;
    [loop] for(uint c=first;c<4&&t<limit;c++)
    {
        float size=HDStep(c);
        float3 start=(origin+dir*t)/size-HDOrigin(c)*8;
        if(!InGrid(int3(floor(start)))) continue;
        float3 end=max(-start*inv,(128-start)*inv);
        float stop=min((limit-t)/size,min(end.x,min(end.y,end.z)));
        float u=0;
        float vis=1;
        [loop] for(uint j=0;j<512&&u<stop;j++)
        {
            float3 p=start+dir*u;
            float d=Field(p,c);
            if(d<epsilon) { hit=p; cascade=c; visibility=vis; return true; }
            vis=min(vis,d);
            u+=d;
        }
        t+=size*(stop+0.0001f);
    }
    return false;
}
#endif
