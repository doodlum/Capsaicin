/* Adapted from Godot sdfgi_integrate.glsl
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

// Godot SDFGI's nine real SH coefficients and normalized cosine kernel.
float SDFBasis(uint i,float3 n)
{
    float values[9]={0.282095f,0.488603f*n.y,0.488603f*n.z,0.488603f*n.x,
        1.092548f*n.x*n.y,1.092548f*n.y*n.z,0.315392f*(3*n.z*n.z-1),
        1.092548f*n.x*n.z,0.546274f*(n.x*n.x-n.y*n.y)};
    return values[i];
}

groupshared float3 sdfSamples[64],sdfDirections[64];
groupshared uint sdfAge;

[numthreads(8,8,1)]
void SDFIntegrate(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint c=group.z/17;
    int3 world=HDOrigin(c)+int3(group.x,group.y,group.z%17);
    uint probe=HDProbe(world,c);
    uint key=SplitHash(uint(world.x))^SplitHash(uint(world.y)+9357)^SplitHash(uint(world.z)+73821);
    if(!lane)
    {
        uint2 old=g_HDKeys[probe];
        sdfAge=old.x==key?old.y:0;
        g_HDKeys[probe]=uint2(key,min(sdfAge+1,8u));
    }
    // Same Vogel sequence over the history window, permuted to include
    // both hemispheres in each frame, including newly scrolled probes.
    uint phase=g_HDFrame&7;
    uint index=lane*8+(phase^(lane&1));
    float angle=index*2.39996323f+(key&65535)*(2*PI/65536);
    float polar=sqrt((index+0.5f)/512.0f)*0.5f*PI;
    float3 dir=float3(cos(angle)*sin(polar),sin(angle)*sin(polar),cos(polar)*((index&1)?1:-1));
    float3 start=(float3(world)*8+dir*1.1f/max(abs(dir.x),max(abs(dir.y),abs(dir.z))))*HDStep(c);
    uint hit=HDTrace(start,dir,c,1e5f);
    sdfDirections[lane]=dir;
    sdfSamples[lane]=clamp(HDLight(hit,dir),0,255);
    GroupMemoryBarrierWithGroupSync();
    if(lane>=9) return;
    float3 coeff=0;
    [loop] for(uint j=0;j<64;j++) coeff+=sdfSamples[j]*SDFBasis(lane,sdfDirections[j]);
    uint bin=probe*9+lane;
    uint slot=bin*8+phase;
    float3 total=sdfAge?g_HDSum[bin].rgb:0;
    if(sdfAge==8) total-=unpackHalf4(g_HDHistory[slot]).rgb;
    uint2 value=packHalf4(float4(coeff*(FOUR_PI/64),0));
    g_HDHistory[slot]=value;
    g_HDSum[bin]=float4(total+unpackHalf4(value).rgb,min(sdfAge+1,8u));
}

groupshared float3 sdfCoeffs[9];
[numthreads(8,8,1)]
void SDFFilter(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint probe=group.x+17*(group.y+9*group.z);
    if(lane<9)
    {
        float4 value=g_HDSum[probe*9+lane];
        sdfCoeffs[lane]=value.xyz/max(value.w,1);
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint j=lane;j<100;j+=64)
    {
        uint2 p=uint2(j%10,j/10);
        uint2 q=p;
        if(q.x==0||q.x==9) q=uint2(clamp(q.x,1u,8u),9-q.y);
        if(q.y==0||q.y==9) q=uint2(9-q.x,clamp(q.y,1u,8u));
        float3 n=HDDecode((float2(q)-0.5f)/8);
        float3 diffuse=0,radiance=0;
        [unroll] for(uint i=0;i<9;i++)
        {
            float3 term=sdfCoeffs[i]*SDFBasis(i,n);
            diffuse+=term*(i==0?1.0f:i<=3?2.0f/3.0f:0.25f);
            radiance+=term;
        }
        g_HDWriteDiffuse[HDTile(probe)+p]=float4(max(0,diffuse),1);
#ifndef DISABLE_SPECULAR_MATERIALS
        g_HDWriteSpecular[HDTile(probe)+p]=float4(max(0,radiance),1);
#endif
    }
}
