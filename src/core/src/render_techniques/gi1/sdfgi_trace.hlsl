/* Adapted from Godot sdfgi_preprocess.glsl and sdfgi_integrate.glsl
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

StructuredBuffer<uint> g_SDFSrc, g_SDFNearest;
RWStructuredBuffer<uint> g_SDFDst;
RWTexture3D<float> g_SDFWrite;
Texture3D<float> g_SDFField;
uint g_SDFStride;

uint SDFIndex(uint3 v) { return v.x+128*(v.y+64*v.z); }
int3 SDFUnpack(uint seed)
{
    return int3(seed&127,(seed>>7)&63,(seed>>13)&127);
}

[numthreads(8,8,4)]
void SDFSeed(uint3 v:SV_DispatchThreadID)
{
    uint c=v.z/128;
    if(!(g_HDDirty&(1u<<c))) return;
    uint3 p=v&uint3(hdSize-1);
    g_SDFDst[SDFIndex(v)]=g_HDVoxels[HDIndex(p,c)] ? SDFIndex(p)+1 : 0;
}

// Full resolution jump flood. Propagate nearest occupied coordinates
// in local cascade space so opposite sides of the scroll never meet.
[numthreads(8,8,4)]
void SDFJump(uint3 v:SV_DispatchThreadID)
{
    uint c=v.z/128;
    if(!(g_HDDirty&(1u<<c))) return;
    int3 p=int3(v)&(hdSize-1);
    uint seed=0;
    float best=65536;
    [loop] for(int i=0;i<27;i++)
    {
        int3 q=p+(int3(i%3,(i/3)%3,i/9)-1)*int(g_SDFStride);
        if(any(q<0)||any(q>=hdSize)) continue;
        uint candidate=g_SDFSrc[SDFIndex(uint3(q))+(c<<20)];
        if(!candidate) continue;
        float3 delta=SDFUnpack(candidate-1)-p;
        float d=dot(delta,delta);
        if(d<best) { best=d; seed=candidate; }
    }
    g_SDFDst[SDFIndex(v)]=seed;
    // Store Godot's decoded distance in cell units, with -1 inside.
    if(g_SDFStride==1) g_SDFWrite[v]=best==0 ? -1.0f : sqrt(best);
}

uint HDTrace(float3 origin,float3 dir,uint first,float limit)
{
    float3 inv=(2*step(0,dir)-1)/max(abs(dir),1e-7f);
    float t=0;
    [loop] for(uint c=first;c<4 && t<limit;c++)
    {
        float size=HDStep(c);
        float3 start=(origin+dir*t)/size-HDOrigin(c)*8;
        if(any(start<0)||any(start>=hdSize)) continue;
        float3 end=max(-start*inv,(hdSize-start)*inv);
        float stop=min((limit-t)/size,min(end.x,min(end.y,end.z)));
        float u=0;
        [loop] for(uint i=0;i<192 && u<stop;i++)
        {
            float3 p=start+dir*u;
            float3 texel=clamp(p,0.5f,float3(hdSize)-0.5f);
            texel.z+=128*c;
            float d=g_SDFField.SampleLevel(g_LinearSampler,texel/float3(128,64,512),0);
            if(d<0.05f)
            {
                uint seed=g_SDFNearest[SDFIndex(uint3(p))+(c<<20)];
                if(seed) return HDIndex(uint3(SDFUnpack(seed-1)),c)+1;
            }
            u+=max(0.05f,d);
        }
        t+=size*(stop+0.001f);
    }
    return 0;
}
