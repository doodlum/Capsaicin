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

#include "sdf_field.hlsl"
[numthreads(256,1,1)]
void HDClear(uint3 id:SV_DispatchThreadID)
{
    if(!(g_HDDirty&(1u<<id.y))) return;
    uint3 v=uint3(id.x&127,(id.x>>7)&127,id.x>>14);
#ifdef GODOT_OCCLUSION
    g_HDVisibility[HDIndex(v,id.y)]=0;
#endif
    if(!HDExposed(v,id.y)) return;
    g_HDVoxels[HDIndex(v,id.y)]=0;
    g_HDRegions[HDIndex(v,id.y)]=0;
}
float3 HDPermute(float3 v,uint a) { return a==0?v.yzx:a==1?v.zxy:v; }
// Project each triangle along all three axes at voxel centers.
// Preserve all facing bits even when several fragments share a voxel.
#ifdef GI1_SDF_TRACE
// GI-1's field tracer marks long, narrow triangles separately. Centre sampling misses most of a
// triangle narrower than a voxel, and rays pass through it: sky leaked between the slats of the
// breakfast room's blind. Filling every voxel such triangles touch closed the blind instead, and
// the room lost 80% of its light. These voxels are solid in the field, so the march stops at
// them, and carry only bit 6, so the tracer finishes the ray exactly against the triangles.
// The marks of a dirty cascade are redone whole, not only in exposed slabs.
// Narrower than half a voxel and longer than four. Longer than two sent many more rays in Sponza
// to the exact test (1.0 against 0.85 ms for screen probes), longer than eight saved little more.
// The breakfast room's blind is lit correctly at all three.
static const float sdfThinHeight=0.5f,sdfThinLength=4.0f;
bool SDFThinTriangle(float3 a,float3 b,float3 d,uint i,uint c,uint material)
{
#ifndef DISABLE_ALPHA_TESTING
    // Cutout cards keep centre sampling, which tests their alpha.
    if(asuint(g_MaterialBuffer[material].normal_alpha_side.w)!=0) return false;
#endif
    float3 p0=a,p1=b,q=d;
    if(length(d-b)>length(p1-p0)) { p0=b; p1=d; q=a; }
    if(length(a-d)>length(p1-p0)) { p0=d; p1=a; q=b; }
    float3 edge=p1-p0;
    float len=length(edge);
    float3 across=q-p0-edge*dot(q-p0,edge)/max(len*len,1e-12f);
    float height=length(across);
    // Small triangles of a dense mesh cover voxel centres together; only slivers are marked.
    if(height>=sdfThinHeight || len<sdfThinLength) return false;
    // Walk the long edge in quarter voxels and cross the triangle's height at each step.
    float apex=saturate(dot(q-p0,edge)/(len*len));
    uint steps=min(2048u,uint(ceil(len*4))+1);
    int3 last=int3(-1000,-1000,-1000);
    [loop] for(uint k=0;k<=steps;k++)
    {
        float s=float(k)/steps;
        float h=s<apex?s/max(apex,1e-6f):(1-s)/max(1-apex,1e-6f);
        [loop] for(uint j=0;j<=2;j++)
        {
            int3 v=int3(floor(p0+edge*s+across*(h*j/2)));
            if(all(v==last) || !InGrid(v)) continue;
            last=v;
            uint voxel=HDIndex(uint3(v),c);
            InterlockedMax(g_HDVoxels[voxel],i+1);
            InterlockedOr(g_HDRegions[voxel],1u<<6);
        }
    }
    return true;
}
#endif
[numthreads(64,1,1)]
void HDVoxelize(uint3 id:SV_DispatchThreadID)
{
    uint i=id.x+4194240*id.z,c=id.y;
    if(i>=g_HDCount || !(g_HDDirty&(1u<<c))) return;
    uint2 ref=g_HDTriangles[i];
    Instance inst=g_InstanceBuffer[ref.x];
    TriangleNormUV tri=fetchVerticesNormUV(inst,ref.y);
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    float3 origin=HDOrigin(c)*8;
    float3 a=transformPoint(tri.v0,tr)*yScale/HDStep(c)-origin;
    float3 b=transformPoint(tri.v1,tr)*yScale/HDStep(c)-origin;
    float3 d=transformPoint(tri.v2,tr)*yScale/HDStep(c)-origin;
    if(any(max(a,max(b,d))<0)||any(min(a,min(b,d))>=hdSize)) return;
#ifdef GI1_SDF_TRACE
    if(SDFThinTriangle(a,b,d,i,c,inst.material_index)) return;
#endif
    int3 shift=HDShift(c);
    if(all(min(a,min(b,d))+shift>=0)&&all(max(a,max(b,d))+shift<hdSize)) return;
    [loop] for(uint axis=0;axis<3;axis++)
    {
        float3 A=HDPermute(a,axis),B=HDPermute(b,axis),D=HDPermute(d,axis);
        float3 n=cross(B-A,D-A);
        if(abs(n.z)<1e-9f) continue;
        int2 lo=max(0,int2(ceil(min(A,min(B,D)).xy-0.5f)));
        int2 hi=min(127,int2(floor(max(A,max(B,D)).xy-0.5f)));
        [loop] for(int y=lo.y;y<=hi.y;y++)
        [loop] for(int x=lo.x;x<=hi.x;x++)
        {
            float2 delta=float2(x,y)+0.5f-A.xy;
            float2 bc=float2(dot(delta,float2(D.y-A.y,A.x-D.x)),
                             dot(delta,float2(A.y-B.y,B.x-A.x)))/n.z;
            if(any(bc<0)||bc.x+bc.y>1) continue;
            int z=int(floor(A.z-dot(delta,n.xy)/n.z));
            if(z<0 || z>=128) continue;
            uint3 v=axis==0?uint3(z,x,y):axis==1?uint3(y,z,x):uint3(x,y,z);
            if(!HDExposed(v,c)) continue;
#ifndef DISABLE_ALPHA_TESTING
            Material material=g_MaterialBuffer[inst.material_index];
            if(asuint(material.normal_alpha_side.w)!=0)
            {
                float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,bc);
                if(MakeMaterialAlpha(material,uv).alpha<=0.5f) continue;
            }
#endif
            float3 normal=transformNormal(interpolate(tri.n0,tri.n1,tri.n2,bc),tr);
            if(dot(normal,normal)<1e-10f) normal=cross(b-a,d-a);
            float3 w=abs(normal);
            uint face=w.x>=max(w.y,w.z)?0:w.y>=w.z?1:2;
            face+=normal[face]<0?3:0;
            InterlockedMax(g_HDVoxels[HDIndex(v,c)],i+1);
            InterlockedOr(g_HDRegions[HDIndex(v,c)],1u<<face);
        }
    }
}
float3 HDDecode(float2 uv)
{
    float2 xy=2*uv-1;
    float3 v=float3(xy,1-dot(abs(xy),1.0f.xx));
    if(v.z<0) v.xy=(1-abs(xy.yx))*(2*step(0,xy)-1);
    return normalize(v);
}
float2 HDEncode(float3 v)
{
    float2 p=v.xy/max(1e-6f,dot(abs(v),1.0f.xxx));
    if(v.z<0) p=(1-abs(p.yx))*(2*step(0,p)-1);
    return 4+3*p;
}
uint HDProbe(int3 world,uint c)
{
    int3 p=(world%hdDim+hdDim)%hdDim;
    return p.x+17*(p.y+17*(p.z+17*c));
}
uint2 HDTile(uint probe) { return uint2(probe%17,probe/17)*8; }
float2 HDUV(uint probe,float3 n) { return (HDTile(probe)+HDEncode(n))/float2(136,9248); }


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
        uint candidate=g_SDFSrc[SDFIndex(uint3(q))+(c<<21)];
        if(!candidate) continue;
        float3 delta=SDFUnpack(candidate-1)-p;
        float d=dot(delta,delta);
        if(d<best) { best=d; seed=candidate; }
    }
    g_SDFDst[SDFIndex(v)]=seed;
    // Store Godot's decoded distance in cell units, with -1 inside.
    if(g_SDFStride==1) g_SDFWrite[v]=best==0 ? -1.0f : min(254.0f,sqrt(best));
}


// Probe-centered 16^3 visibility field. Each thread visits eight octants
// in Manhattan order, crossing the center plane on the major axis.
groupshared float occField[4096];
groupshared uint occFaces[4096];
uint OccIndex(int3 v) { return v.x+16*v.y+256*v.z; }
static const int3 axes[6]={int3(1,0,0),int3(0,1,0),int3(0,0,1),int3(-1,0,0),int3(0,-1,0),int3(0,0,-1)};
[numthreads(8,8,8)]
void HDOcclusion(uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID)
{
    uint c=group.z/17;
    if(!(g_HDDirty&(1u<<c))) return;
    int3 probe=int3(group.xy,group.z%17);
    int3 base=probe*8-8;
    int3 parity=(HDOrigin(c)+probe)&1;
    uint shift=4*(parity.x+2*parity.y+4*parity.z);
    [loop] for(uint k=0;k<8;k++)
    {
        int3 q=int3(local)+8*int3(SplitCorner(k));
        uint idx=OccIndex(q);
        occField[idx]=0;
        occFaces[idx]=InGrid(base+q)?g_HDRegions[HDIndex(base+q,c)]:0;
    }
    GroupMemoryBarrierWithGroupSync();
    [loop] for(int shell=0;shell<22;shell++)
    {
        if(local.x+local.y+local.z==shell)
        {
            int major=local.x<local.y?(local.z<local.y?1:2):(local.z<local.x?0:2);
            [loop] for(uint k=0;k<8;k++)
            {
                int3 bits=SplitCorner(k),dir=1-2*bits;
                int3 q=7+bits-int3(local)*dir;
                if(!InGrid(base+q)||occFaces[OccIndex(q)]) continue;
                float sum=0,weight=0;
                [unroll] for(int j=0;j<3;j++)
                {
                    int3 v=q+dir*(axes[j]+(local[j]==0?axes[major]:int3(0,0,0)));
                    if(!shell || !InGrid(base+v)) continue;
                    if(!occFaces[OccIndex(v)]) { sum+=occField[OccIndex(v)]; weight++; }
                    else if(local[j]) weight++;
                }
                occField[OccIndex(q)]=shell?sum/max(1,weight):1;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    [loop] for(uint k=0;k<8;k++)
    {
        int3 bits=SplitCorner(k),dir=1-2*bits,q=7+bits-int3(local)*dir;
        if(!InGrid(base+q)) continue;
        uint face=occFaces[OccIndex(q)];
        float occ=occField[OccIndex(q)];
        if(face)
        {
            float sum=0,count=0;
            [unroll] for(uint j=1;j<8;j++)
            {
                uint valid=((face&7)&(~k))|((face>>3)&k);
                if((valid&j)!=j) continue;
                int3 v=q+int3(SplitCorner(j))*dir;
                if(InGrid(base+v)&&!occFaces[OccIndex(v)]) { sum+=occField[OccIndex(v)]; count++; }
            }
            occ=sum/max(1,count);
        }
        else
        {
            float visible=0,count=0;
            [unroll] for(uint j=0;j<3;j++)
            {
                uint f=occFaces[OccIndex(q+axes[j]*dir)];
                if(f) { count++; visible+=(f&(1u<<(j+(dir[j]>0?3:0))))?1:0; }
            }
            if(count>0) occ*=visible/count;
        }
        InterlockedOr(g_HDVisibility[HDIndex(base+q,c)],uint(round(saturate(occ)*15))<<shift);
    }
}
float Visibility(float3 cell,int3 probe,uint c)
{
#ifdef GODOT_OCCLUSION
    int3 parity=(HDOrigin(c)+probe)&1;
    uint shift=4*(parity.x+2*parity.y+4*parity.z);
    float3 grid=clamp(cell,probe*8-7.5f,probe*8+7.5f)-0.5f;
    float vis=0;
    [unroll] for(uint k=0;k<8;k++)
    {
        int3 q=clamp(int3(floor(grid))+int3(SplitCorner(k)),0,127);
        vis+=SplitWeight(k,frac(grid))*((g_HDVisibility[HDIndex(q,c)]>>shift)&15);
    }
    return vis/15;
#else
    return 1;
#endif
}

// Whether a probe can see this point. The distance field is traced from the point, pushed off
// its surface, to the probe. A probe behind a wall otherwise lights the room with outside sky.
float ProbeSees(float3 start,int3 q,uint c)
{
    float3 probe=(float3(HDOrigin(c)+q)*8)*HDStep(c);
    float3 delta=probe-start;
    float len=length(delta);
    if(len<1e-4f) return 1;
    float3 hit; uint level; float vis;
    return TraceField(start,delta/len,c,len,0.05f,hit,level,vis) ? 0 : 1;
}
// Move a point near a surface out into free space. Near a corner the normal offset alone can
// leave it inside the neighbouring wall. The field gradient there can point out of the room as
// easily as into it, so the point steps back along the camera ray, which is known to be open.
float3 FreeSpace(float3 world,float3 toEye,uint c)
{
    float3 p=world/HDStep(c)-8*HDOrigin(c);
    float3 best=p;
    [loop] for(uint i=0;i<6;i++)
    {
        float3 q=p+toEye*(0.75f*i);
        if(Field(q,c)>=0.5f) { best=q; break; }
    }
    return (best+8*HDOrigin(c))*HDStep(c);
}
float Peak(float3 a) { return max(a.x,max(a.y,a.z)); }
float3 FetchProbe(int3 q,uint c,float3 n)
{
    return g_HDDiffuse.SampleLevel(g_LinearSampler,HDUV(HDProbe(HDOrigin(c)+q,c),n),0).xyz;
}
// Six signed axes, one contribution per face captured during voxelization.
// Sky light enters on probe misses only. Mesh light comes from emissive voxels.
[numthreads(256,1,1)]
void HDLightVoxels(uint3 id:SV_DispatchThreadID)
{
    uint c=id.y,voxel=id.x+(c<<21);
    uint faces=g_HDRegions[voxel];
    if(!faces) return;
    uint3 raw=uint3(id.x&127,(id.x>>7)&127,id.x>>14);
    uint3 v=uint3(int3(raw)-HDOrigin(c)*8)&127;
    if(g_HDFrame>0 && !g_HDDirty && (voxel&3)!=(g_HDFrame&3)) return;
    uint2 ref=g_HDTriangles[g_HDVoxels[voxel]-1];
    Instance inst=g_InstanceBuffer[ref.x];
    TriangleNormUV tri=fetchVerticesNormUV(inst,ref.y);
    float3x4 tr=g_TransformBuffer[inst.transform_index];
    float3 a=transformPoint(tri.v0,tr), b=transformPoint(tri.v1,tr)-a, d=transformPoint(tri.v2,tr)-a;
    float3 n=cross(b,d);
    float3 cell=float3(v)+0.5f;
    float3 pos=(HDOrigin(c)*8+cell)*HDStep(c);
    float3 delta=pos/yScale-a;
    float2 bc=saturate(float2(dot(cross(delta,d),n),dot(cross(b,delta),n))/max(dot(n,n),1e-16f));
    float2 uv=interpolate(tri.uv0,tri.uv1,tri.uv2,bc/max(1,bc.x+bc.y));
    Material mat=g_MaterialBuffer[inst.material_index];
    MaterialBRDF brdf=MakeMaterialBRDF(mat,uv);
    float3 albedo=floor(saturate(brdf.albedo)*31)/31;
    float3 energy[6];
    [loop] for(uint k=0;k<6;k++)
    {
        energy[k]=0;
        if(!(faces&(1u<<k))) continue;
        float3 axis=axes[k];
        energy[k]=emissiveAlphaScaled(mat,uv).xyz*max(0,dot(axis,normalize(n)));
#ifdef USE_MULTI_BOUNCE
        float4 prev=0;
        float3 grid=cell/8;
        [loop] for(uint j=0;j<8;j++)
        {
            int3 q=int3(grid)+int3(SplitCorner(j));
            int3 old=q+HDShift(c)/8;
            if(any(old<0)||any(old>16)) continue;
            float w=SplitWeight(j,frac(grid))*max(0,dot(axis,normalize(float3(q)-grid)));
            if(w>0)
            {
                w*=Visibility(cell+axis,q,c)*ProbeSees((HDOrigin(c)*8+cell+0.6f*axis)*HDStep(c),q,c);
                prev+=float4(FetchProbe(q,c,axis),1)*w;
            }
        }
        energy[k]+=1.0f*albedo*prev.rgb/max(1e-6f,prev.w);
#endif
    }
    [loop] for(uint li=0;li<getNumberLights();li++)
    {
        Light light=getLight(li);
        if(!isDeltaLight(light)) continue;
        float3 dir,target;
        float3 power=evaluateLightConeSampledAM(light,pos/yScale,normalize(n),0.5f.xx,FOUR_PI/12000,dir,target);
        RayInfo shadow=MakeRayInfoShadow(pos/yScale,normalize(n),target,dir,light);
#if defined(GI1_NRD_GODOT) && !defined(GI1_SOFTWARE)
        // Hardware only: under the software tracer the field marks these triangles solid.
        // The field misses triangles narrower than a voxel, so the sun passed through the
        // breakfast room's blind onto the floor voxels. Test the light with the exact tracer too,
        // from the voxel's triangle on the side facing the light.
        float3 side=normalize(n);
        if(dot(side,dir)<0) side=-side;
        float3 surface=pos/yScale-side*dot(side,pos/yScale-a);
        if(GISharcOccluded(MakeRayInfoShadow(surface,side,target,dir,light),side)) continue;
#endif
        float len=length(dir*yScale);
        dir=normalize(dir*yScale);
        float3 start=pos+(0.48f*sign(dir)+0.4f*dir)*HDStep(c);
        float3 p; uint level; float vis;
        TraceField(start,dir,c,shadow.range.y*len,0.001f,p,level,vis);
        [unroll] for(uint j=0;j<6;j++)
            if(faces&(1u<<j)) energy[j]+=albedo*power*vis*max(0,dot(float3(axes[j]),dir));
    }
    float3 total=0;
    [unroll] for(uint j=0;j<6;j++) total+=energy[j];
    float peak=max(Peak(total),1e-8f);
    uint2 weights=0;
    [unroll] for(uint j=0;j<6;j++) weights[j/3]|=uint(round(255*Peak(energy[j])/peak))<<(8*(j%3));
    g_HDLighting[voxel]=packHalf4(float4(min(total,65000),0));
    g_HDBlocks[voxel]=weights;
}
float3 ReadLight(float3 p,uint c,float3 ray,bool glossy=false)
{
    float3 dx=float3(0.128f,0,0);
    float3 n=float3(Field(p+dx,c)-Field(p-dx,c),Field(p+dx.yxz,c)-Field(p-dx.yxz,c),
                    Field(p+dx.yzx,c)-Field(p-dx.yzx,c));
    n=dot(n,n)>1e-10f?normalize(n):-ray;
    float3 color=0,positive=0,negative=0;
    float3 grid=p-0.5f;
    [loop] for(uint j=0;j<8;j++)
    {
        int3 q=clamp(int3(floor(grid))+int3(SplitCorner(j)),0,127);
        uint seed=g_SDFNearest[SDFIndex(q)+(c<<21)];
        if(!seed) continue;
        int3 nearest=SDFUnpack(seed-1);
        if(any(abs(nearest-q)>1)) continue;
        uint idx=HDIndex(nearest,c);
        float w=SplitWeight(j,frac(grid));
        uint2 packed=g_HDBlocks[idx];
        color+=unpackHalf4(g_HDLighting[idx]).xyz*w;
        positive+=float3((packed.xxx>>uint3(0,8,16))&255)*(w/255);
        negative+=float3((packed.yyy>>uint3(0,8,16))&255)*(w/255);
    }
    if(glossy) return color*0.5f;
    return color*(dot(max(0,n),positive)+dot(max(0,-n),negative));
}

float Basis(uint i,float3 n)
{
    float3 q=n*n;
    float sh[16]={0.282095,0.488603*n.y,0.488603*n.z,0.488603*n.x,
        1.092548*n.x*n.y,1.092548*n.y*n.z,0.315392*(3*q.z-1),1.092548*n.x*n.z,0.546274*(q.x-q.y),
        0.590043*n.y*(3*q.x-q.y),2.890611*n.y*n.x*n.z,0.646360*n.y*(5*q.z-1),
        0.373176*(5*q.z*n.z-3*n.z),0.457045*n.x*(5*q.z-1),1.445305*(q.x-q.y)*n.z,
        0.590043*n.x*(q.x-3*q.y)};
    return sh[i];
}
uint3 GodotHash(uint3 v)
{
    v=((v>>16)^v)*0x45d9f3bu;
    v=((v>>16)^v)*0x45d9f3bu;
    return (v>>16)^v;
}
groupshared float3 gsLight[8],gsDirection[8];
uint ProbeKey(uint3 hash)
{
    return hash.x^(hash.y*19349663u)^(hash.z*83492791u);
}

// Seed newly exposed probes with the parent's SH average (Godot MODE_SCROLL).
// Stable world slots need no copy. Only read overlapping parent slots, so
// concurrent scroll groups never consume another group's writes.
[numthreads(16,1,1)]
void SDFScroll(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint c=group.z/17;
    int3 q=int3(group.xy,group.z%17);
    int3 old=q+HDShift(c)/8;
    if(all(old>=0)&&all(old<=16)) return;
    int3 world=HDOrigin(c)+q;
    float3 parent=world*0.5f;
    float3 sum=0;
    float weight=0;
    [loop] for(uint j=0;j<8;j++)
    {
        int3 w=int3(floor(parent))+int3(SplitCorner(j));
        int3 local=w-HDOrigin(c+1);
        int3 prior=local+HDShift(c+1)/8;
        if(any(local<0)||any(local>16)||any(prior<0)||any(prior>16)) continue;
        float a=SplitWeight(j,frac(parent));
        sum+=a*g_HDSum[16*HDProbe(w,c+1)+lane].rgb;
        weight+=a;
    }
    if(weight<=0) return;
    uint probe=HDProbe(world,c);
    int3 value=int3(clamp(sum/(30*weight),-32768,32767));
    uint bin=probe*16+lane;
    uint2 packed=uint2((value.x&65535)|(uint(value.y)<<16),value.z&65535);
    [loop] for(uint j=0;j<30;j++) g_HDHistory[bin*30+j]=packed;
    g_HDSum[bin]=float4(value*30,0);
    if(!lane) g_HDKeys[probe]=uint2(ProbeKey(GodotHash(uint3(world))),30);
}

groupshared uint gsAge;
[numthreads(16,1,1)]
void SDFIntegrate(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint c=group.z/17;
    int3 world=HDOrigin(c)+int3(group.xy,group.z%17);
    uint probe=HDProbe(world,c);
    uint3 hash=GodotHash(uint3(world));
    uint phase=g_HDFrame%30;
    if(!lane)
    {
        uint key=ProbeKey(hash);
        uint2 old=g_HDKeys[probe];
        gsAge=old.x==key?old.y:0;
        g_HDKeys[probe]=uint2(key,min(gsAge+1,30u));
    }
    if(lane<8)
    {
        float angle=frac(sin(dot(float3(hash&0xfffff),float3(12.9898,78.233,137.13451)))*43758.5453);
        uint index=phase+lane*30;
        float theta=index*2.39996323f+angle;
        float polar=sqrt((index+0.5f)/240.0f)*PI*0.5f;
        float3 dir=normalize(float3(cos(theta)*sin(polar),sin(theta)*sin(polar),cos(polar)*((index&1)?1:-1))*yScale);
        float3 origin=(float3(world)*8+dir*1.1f/Peak(abs(dir)))*HDStep(c);
        float3 hit; uint level; float vis;
        float3 light=0;
        if(g_UseDirectLighting)
        {
            bool found=TraceField(origin,dir,c,1e5f,0.05f,hit,level,vis);
#if defined(GI1_NRD_GODOT) && !defined(GI1_SOFTWARE)
            // Hardware only, as for the voxels' shadow rays.
            // The field misses triangles narrower than a voxel, and the probes saw the sky through
            // the breakfast room's blind. Trace the exact geometry up to the field's hit; where it
            // stops first, read the voxel light there.
            float3 from=origin/yScale,toward=normalize(dir/yScale);
            float far=found ? length((hit+HDOrigin(level)*8)*HDStep(level)/yScale-from) : MAX_HIT_DISTANCE;
            RayInfo exact;
            exact.origin=from;
            exact.direction=toward;
            exact.range=float2(0,far);
            HitInfo blocker;
            float te;
            if(GISharcTrace(exact,0,0,blocker,te) && te<far-HDStep(c)/yScale.y)
            {
                float3 at=(from+toward*te)*yScale;
                found=false;
                [loop] for(uint k=c;k<4 && !found;k++)
                {
                    float3 cellPos=at/HDStep(k)-HDOrigin(k)*8;
                    if(InGrid(int3(floor(cellPos)))) { hit=cellPos; level=k; found=true; }
                }
                // Past the field: nothing to read, and the sky is blocked.
                if(!found) { light=0; hit=0; level=4; }
            }
#endif
            if(found) light=ReadLight(hit,level,dir);
#if defined(GI1_NRD_GODOT) && !defined(GI1_SOFTWARE)
            else if(level==4) light=0;
#endif
            else light=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,dir,2).rgb;
        }
        gsDirection[lane]=dir;
        gsLight[lane]=light;
    }
    GroupMemoryBarrierWithGroupSync();
    float3 sum=0;
    [unroll] for(uint j=0;j<8;j++) sum+=gsLight[j]*Basis(lane,gsDirection[j]);
    int3 value=int3(clamp(sum*(4.0f/8*1024),-32768,32767));
    uint bin=probe*16+lane,slot=bin*30+phase;
    int3 accum=0;
    if(gsAge) accum=int3(g_HDSum[bin].rgb);
    if(gsAge==30)
    {
        uint2 old=g_HDHistory[slot];
        accum-=int3(old.x<<16,old.x,old.y<<16)>>16;
    }
    g_HDHistory[slot]=uint2((value.x&65535)|(uint(value.y)<<16),value.z&65535);
    g_HDSum[bin]=float4(accum+value,0);
}

groupshared float3 coeff[16];
[numthreads(64,1,1)]
void SDFFilter(uint3 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    uint probe=group.x+17*(group.y+17*group.z);
    if(lane<16) coeff[lane]=g_HDSum[probe*16+lane].rgb*(PI/(30*1024));
    GroupMemoryBarrierWithGroupSync();
    uint2 p=uint2(lane%8,lane/8),q=p;
    if(q.x==0||q.x==7) q=uint2(clamp(q.x,1u,6u),7-q.y);
    if(q.y==0||q.y==7) q=uint2(7-q.x,clamp(q.y,1u,6u));
    float3 n=HDDecode((float2(q)-0.5f)/6);
    float3 diffuse=0,radiance=0;
    [unroll] for(uint i=0;i<16;i++)
    {
        float3 term=coeff[i]*Basis(i,n);
        diffuse+=term*(i==0?1.0f:i<=3?2.0f/3.0f:i<=8?0.25f:0);
        radiance+=term;
    }
    g_HDWriteDiffuse[HDTile(probe)+p]=float4(max(0,diffuse),1);
#ifndef DISABLE_SPECULAR_MATERIALS
    g_HDWriteSpecular[HDTile(probe)+p]=float4(max(0,radiance),1);
#endif
}
static float gatherSeen;
static float3 gatherToEye;
// Off only for the last resort, where every probe in reach is blocked: then Godot's soft weights apply.
static bool gatherStrict=true;
float3 GatherGodot(uint c,float3 pos,float3 n,float3 refl,float r,out float3 spec,out float occ)
{
    float3 grid=clamp(pos/(8*HDStep(c))-HDOrigin(c)+n*(1.1f/8),0.0001f,15.9999f);
    float4 sum=0;
    spec=0; occ=0;
    float3 start=FreeSpace(pos+n*1.1f*HDStep(c),gatherToEye,c);
    [loop] for(uint j=0;j<8;j++)
    {
        int3 q=int3(grid)+int3(SplitCorner(j));
        float tri=SplitWeight(j,frac(grid));
        float v=Visibility(grid*8,q,c);
        // A blocked probe gets no weight at all. Even a small one returns the outdoor light at full
        // strength once the sum is normalized and every probe is blocked.
        float sees=gatherStrict?ProbeSees(start,q,c):1;
        occ+=tri*v*sees;
        float w=tri*max(0.005f,dot(n,normalize(float3(q)-grid)))*max(0.01f,v)*sees;
        sum+=float4(FetchProbe(q,c,n),1)*w;
#ifndef DISABLE_SPECULAR_MATERIALS
        float2 uv=HDUV(HDProbe(HDOrigin(c)+q,c),refl);
        float3 s=r<0.99f?g_HDSpecular.SampleLevel(g_LinearSampler,uv,0).rgb:0;
        if(r>0.2f) s=lerp(s,g_HDDiffuse.SampleLevel(g_LinearSampler,uv,0).rgb,(r-0.2f)*1.25f);
        spec+=w*s;
#endif
    }
    spec/=max(sum.w,1e-8f);
    gatherSeen=sum.w;
    return sum.rgb/max(sum.w,1e-8f);
}
#ifdef GI1_NRD_GODOT
// Diffuse light leaving a surface at world, lit by the probes, as HDResolve gathers it: the finest
// cascade that holds the point, coarser ones where no probe there sees it, and the blend between
// cascades. toward points back along the ray that reached the surface. Times albedo, this is the
// bounce light at one of ReBLUR's hits.
float3 GodotDiffuse(float3 world,float3 normal,float3 toward)
{
    float3 n=normalize(normal*yScale),pos=world*yScale;
    uint c=0;
    [loop] for(;c<4;c++) if(InGrid(int3(floor(pos/HDStep(c)-8*HDOrigin(c))))) break;
    if(c==4) return g_EnvironmentBuffer.SampleLevel(g_TextureSampler,normal,6).rgb;
    gatherToEye=normalize(toward*yScale);
    float3 spec;
    float occ;
    float3 diffuse=GatherGodot(c,pos,n,n,1,spec,occ);
    uint used=c;
    [loop] while(gatherSeen<=0 && used<3) { used++; diffuse=GatherGodot(used,pos,n,n,1,spec,occ); }
    if(gatherSeen<=0) { gatherStrict=false; diffuse=GatherGodot(c,pos,n,n,1,spec,occ); gatherStrict=true; }
    // HDResolve blends on the distance from the camera; here the cascade is centred there as well.
    float blend=used==c && c<3 ? smoothstep(5.5f,7.5f,Peak(abs(pos-g_Eye*yScale))/(8*HDStep(c))) : 0;
    if(blend>0)
    {
        float3 other=GatherGodot(c+1,pos,n,n,1,spec,occ);
        if(gatherSeen>0) diffuse=lerp(diffuse,other,blend);
    }
    return diffuse;
}
#endif
#ifndef DISABLE_SPECULAR_MATERIALS
float4 ReflectionStep(float3 pos,uint c,float softness,out float distanceWorld)
{
    float3 p=pos/HDStep(c)-8*HDOrigin(c);
    float d=Field(p,c)-0.1f;
    distanceWorld=d*HDStep(c);
    if(d>=softness) return 0;
    return float4(ReadLight(p,c,float3(0,1,0),true),1)*saturate(1-d/softness);
}

// Godot gi.glsl marches toward coarser cascades only, blending both
// distance and premultiplied light over each spherical shell.
float3 SharpReflection(float3 pos,float3 eye,float3 n,float3 dir,float rough,float3 probe)
{
    float base=length(pos-eye);
    uint c=0;
    while(c<3 && base>=60*HDStep(c)) c++;
    float radius=60*HDStep(c),prev=c==0?0:radius*0.5f;
    float bias=(1+(base-prev)/(radius-prev))*1.1f;
    pos+=(dir/Peak(abs(dir))+n*1.4f)*bias*HDStep(c);
    float b=saturate(rough*5),softness=0.2f+b*4;
    float4 light=0;
    [loop] for(uint j=0;j<256;j++)
    {
        float r=length(pos-eye);
        if(r>=60*HDStep(3)||light.a>0.99f) break;
        while(c<3 && r>=60*HDStep(c)) c++;
        float distanceWorld;
        float4 hit=ReflectionStep(pos,c,softness,distanceWorld);
        if(c<3)
        {
            radius=60*HDStep(c);
            prev=c==0?0:radius*0.5f;
            float mixWeight=saturate((r-prev)/(radius-prev)),otherDistance;
            float4 other=ReflectionStep(pos,c+1,softness,otherDistance);
            hit=lerp(hit,other,mixWeight);
            distanceWorld=lerp(distanceWorld,otherDistance,mixWeight);
        }
        light+=hit;
        pos+=dir*distanceWorld;
    }
    float a=saturate(light.a)*(1-b);
    float3 env=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,normalize(dir/yScale),0).rgb;
    return light.rgb*(a/max(light.a,1e-5f))+probe*b+env*(1-a-b);
}
#endif
#include "hd_debug.hlsl"
[numthreads(8,8,1)]
void HDResolve(uint2 p:SV_DispatchThreadID)
{
    if(any(p>=g_BufferDimensions)) return;
    if(!SplitVisible(p)) { g_IrradianceBuffer[p]=0; g_ReflectionBuffer[p]=0; return; }
    float3 world=SplitPosition(p);
    float3 normal=normalize(2*g_ShadingNormalBuffer[p].xyz-1);
    float3 n=normalize(normal*yScale),pos=world*yScale,eye=g_Eye*yScale;
    float3 refl=normalize(reflect(normalize(world-g_Eye),normal)*yScale);
    float rough=g_RoughnessBuffer[p].x;
    uint c=0;
    [loop] for(;c<4;c++) if(InGrid(int3(floor(pos/HDStep(c)-8*HDOrigin(c))))) break;
    float3 sky=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,n,6).rgb;
    float3 reflectionSky=g_EnvironmentBuffer.SampleLevel(g_TextureSampler,normalize(refl/yScale),rough*6).rgb;
    float3 diffuse=sky,spec=reflectionSky;
    gatherToEye=normalize(eye-pos);
    float occ=0;
    if(c<4)
    {
        diffuse=GatherGodot(c,pos,n,refl,rough,spec,occ);
        // No probe in reach sees this point. Try the coarser cascades, whose probes are farther apart.
        uint used=c;
        [loop] while(gatherSeen<=0 && used<3) { used++; float o2; diffuse=GatherGodot(used,pos,n,refl,rough,spec,o2); }
        if(gatherSeen<=0) { gatherStrict=false; diffuse=GatherGodot(c,pos,n,refl,rough,spec,occ); gatherStrict=true; }
        float blend=used==c ? smoothstep(5.5f,7.5f,Peak(abs(pos-eye))/(8*HDStep(c))) : 0;
        if(blend>0)
        {
            float3 other=sky,gloss=reflectionSky; float v;
            if(c<3) other=GatherGodot(c+1,pos,n,refl,rough,gloss,v);
            // Keep this cascade where the coarser one sees nothing.
            if(c<3 && gatherSeen<=0) blend=0;
            diffuse=lerp(diffuse,other,blend);
            spec=lerp(spec,gloss,blend);
        }
    }
#ifndef DISABLE_SPECULAR_MATERIALS
    if(c<4 && rough<0.2f) spec=SharpReflection(pos,eye,n,refl,rough,spec);
#endif
    if(g_HDDebug==1) diffuse=c==0?float3(0,1,0):c==1?float3(0,0,1):c==2?float3(1,0,0):float3(1,1,0);
    if(g_HDDebug==2) diffuse=occ.xxx;
    if(g_HDDebug==3)
    {
        float3 hit; uint level; float vis;
        if(TraceField(eye,normalize(pos-eye),0,1e5f,0.05f,hit,level,vis))
            diffuse=frac(float3(0.135f,0.921f,0.387f)*float(SplitHash(HDIndex(uint3(hit),level))&65535));
        else diffuse=0;
    }
    float raw=1;
    if(g_HDDebug==4 || g_HDDebug==5)
    {
        float3 hit; uint level; float vis;
        float3 ray=normalize(pos-eye);
        diffuse=0;
        if(TraceField(eye,ray,0,1e5f,0.05f,hit,level,vis))
        {
            float3 dx=float3(0.5f,0,0);
            float3 g=float3(Field(hit+dx,level)-Field(hit-dx,level),Field(hit+dx.yxz,level)-Field(hit-dx.yxz,level),
                            Field(hit+dx.yzx,level)-Field(hit-dx.yzx,level));
            g=dot(g,g)>1e-10f?normalize(g/yScale):-ray;
            diffuse=g_HDDebug==4?ReadLight(hit,level,ray):0.5f+0.5f*g;
        }
        raw=hdRawDebug;
    }
    if(g_HDDebug==6 || g_HDDebug==7) raw=hdRawDebug;
    if(g_HDDebug==7)
    {
        int3 q; float3 sn;
        float3 view=pos-eye;
        if(HDProbeSpheres(eye,normalize(view),length(view),HDOrigin(0),hdDim,8*HDStep(0),0.6f*HDStep(0),q,sn)>=0)
            diffuse=FetchProbe(q,0,sn);
    }
    if(raw>1) { g_IrradianceBuffer[p]=float4(diffuse,raw); g_ReflectionBuffer[p]=0; return; }
    g_IrradianceBuffer[p]=float4(PI*diffuse,1);
    g_ReflectionBuffer[p]=float4(spec,1);
}
