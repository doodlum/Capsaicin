/* Adapted from TinyBVH kernels/traverse_cwbvh.slang by Daniel Johansson
MIT License

Copyright (c) 2024 Jacco Bikker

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
StructuredBuffer<float4> g_SWNodes, g_SWTriangles;
#define CWBVH_STACK 48
#define CWBVH_TRI_STRIDE 3
float4 cwbvh_unpack_q8x4( const uint w )
{
	const uint m = 0x007F8000u, b = 0x3F800000u; // mantissa slot 22..15, exponent 0
	return asfloat( (uint4( w << 15, w << 7, w >> 1, w >> 9 ) & m) | b );
}

// Slab test of 4 of the 8 children of a node; returns their bits in the hit mask.
uint cwbvh_child_hits( const uint meta4, const uint octinv4,
	const float4 lox4, const float4 hix4, const float4 loy4, const float4 hiy4, const float4 loz4, const float4 hiz4,
	const float3 idir, const float3 orig, const float tmax )
{
	const uint is_inner4 = (meta4 & (meta4 << 1)) & 0x10101010u;
	// expand the 0x10 marker in each byte to 0xFF: (x << 4) - (x >> 4) is
	// 0x100 - 0x01 per marked byte, with no carry into the neighbours.
	const uint inner_mask4 = (is_inner4 << 4) - (is_inner4 >> 4);
	const uint bit_index4 = (meta4 ^ (octinv4 & inner_mask4)) & 0x1F1F1F1Fu;
	const uint child_bits4 = (meta4 >> 5) & 0x07070707u;
	const float4 tmin4 = max( max( max( mad( lox4, idir.x, orig.x ), mad( loy4, idir.y, orig.y ) ), mad( loz4, idir.z, orig.z ) ), 0.0f );
	const float4 tmax4 = min( min( min( mad( hix4, idir.x, orig.x ), mad( hiy4, idir.y, orig.y ) ), mad( hiz4, idir.z, orig.z ) ), tmax );
	uint hitmask = 0;
	[unroll] for (uint i = 0; i < 4; i++) if (tmin4[i] <= tmax4[i])
		hitmask |= ((child_bits4 >> (i * 8)) & 255u) << ((bit_index4 >> (i * 8)) & 31u);
	return hitmask;
}

// A shadow ray returns at its first accepted hit. Other rays return the closest GI-1 hit.
bool SWTraverse(RayInfo ray, bool anyHit, out HitInfo hit, out float tmax)
{
    hit=(HitInfo)0;
    const float3 O=ray.origin,D=ray.direction,rD=clamp(rcp(D),-1e27f,1e27f);
    bool found=false;
	// prepare traversal
	uint stack[CWBVH_STACK];
	uint stackPtr=0;
    tmax=ray.range.y;
	const uint octinv4 = (7 - ((D.x < 0 ? 4 : 0) | (D.y < 0 ? 2 : 0) | (D.z < 0 ? 1 : 0))) * 0x1010101u;
	const float3 rDs = rD * 256.0f; // per-ray, hoisted out of the node loop.
	uint2 ngroup = uint2( 0, 0x80000000u ), tgroup = uint2( 0, 0 );
	uint parentNode = 0;
	while (true)
	{
		const uint imask = ngroup.y;
		const uint child_bit_index = firstbithigh( ngroup.y );
		const uint child_node_base_index = ngroup.x;
		ngroup.y &= ~(1u << child_bit_index);
		// a stack entry is the parent node and the hit bits left: the node gives back the rest
		if (ngroup.y > 0x00FFFFFFu && stackPtr < CWBVH_STACK) stack[stackPtr++] = (parentNode << 8) | (ngroup.y >> 24);
		{
			const uint slot_index = (child_bit_index - 24) ^ (octinv4 & 255);
			const uint relative_index = countbits( imask & ~(0xFFFFFFFFu << slot_index) );
			const uint nodeIndex = child_node_base_index + relative_index;
			const uint child_node_index = nodeIndex * 5;
			const float4 n0 = g_SWNodes[child_node_index + 0], n1 = g_SWNodes[child_node_index + 1];
			const float4 n2 = g_SWNodes[child_node_index + 2], n3 = g_SWNodes[child_node_index + 3];
			const float4 n4 = g_SWNodes[child_node_index + 4];
			// n0.w packs three 127-biased quantization exponents plus imask, so each
			// byte is already an IEEE-754 exponent field: (b << 23) is 2^e directly.
			const uint e4 = asuint( n0.w );
			parentNode = nodeIndex;
			ngroup.x = asuint( n1.x );
			tgroup = uint2( asuint( n1.y ), 0 );
			const float3 idir = float3( asfloat( (e4 & 255) << 23 ) * rDs.x,
				asfloat( ((e4 >> 8) & 255) << 23 ) * rDs.y, asfloat( ((e4 >> 16) & 255) << 23 ) * rDs.z );
			const float3 orig = (n0.xyz - O) * rD - idir;
			uint hitmask = cwbvh_child_hits( asuint( n1.z ), octinv4, // first 4
				cwbvh_unpack_q8x4( asuint( rD.x < 0 ? n3.z : n2.x ) ), cwbvh_unpack_q8x4( asuint( rD.x < 0 ? n2.x : n3.z ) ),
				cwbvh_unpack_q8x4( asuint( rD.y < 0 ? n4.x : n2.z ) ), cwbvh_unpack_q8x4( asuint( rD.y < 0 ? n2.z : n4.x ) ),
				cwbvh_unpack_q8x4( asuint( rD.z < 0 ? n4.z : n3.x ) ), cwbvh_unpack_q8x4( asuint( rD.z < 0 ? n3.x : n4.z ) ),
				idir, orig, tmax );
			hitmask |= cwbvh_child_hits( asuint( n1.w ), octinv4, // second 4
				cwbvh_unpack_q8x4( asuint( rD.x < 0 ? n3.w : n2.y ) ), cwbvh_unpack_q8x4( asuint( rD.x < 0 ? n2.y : n3.w ) ),
				cwbvh_unpack_q8x4( asuint( rD.y < 0 ? n4.y : n2.w ) ), cwbvh_unpack_q8x4( asuint( rD.y < 0 ? n2.w : n4.y ) ),
				cwbvh_unpack_q8x4( asuint( rD.z < 0 ? n4.w : n3.y ) ), cwbvh_unpack_q8x4( asuint( rD.z < 0 ? n3.y : n4.w ) ),
				idir, orig, tmax );
			ngroup.y = (hitmask & 0xFF000000u) | (e4 >> 24);
			tgroup.y = hitmask & 0x00FFFFFFu;
		}
		// process the triangles referenced by the current triangle group
		while (tgroup.y != 0)
		{
			const uint triangleIndex = firstbithigh( tgroup.y );
			const uint triAddr = tgroup.x + triangleIndex * CWBVH_TRI_STRIDE;
			tgroup.y -= 1u << triangleIndex;
		
			// Moeller-Trumbore, iquilezles.org version. Tris are stored as 3x16 bytes:
			// two edges plus vertex 0, whose w holds the original primitive index.
			const float3 e1 = g_SWTriangles[triAddr].xyz;
			const float3 e2 = g_SWTriangles[triAddr + 1].xyz;
			const float4 v0 = g_SWTriangles[triAddr + 2];
			const float3 r = cross( D, e1 );
			const float a = dot( e2, r );
			const float f = 1 / a;
			const float3 s = O - v0.xyz;
			const float u = f * dot( s, r );
			const float3 q = cross( s, e2 );
			const float v = f * dot( D, q );
			if (!(u >= 0 && v >= 0 && u + v <= 1)) continue;
			const float d = f * dot( e1, q );
			if (!(d >= ray.range.x && d < tmax)) continue;
            HitInfo h;
            h.instanceIndex=asuint(g_SWTriangles[triAddr].w);
            h.primitiveIndex=asuint(g_SWTriangles[triAddr+1].w);
            h.geometryIndex=0;
            h.frontFace=a>0;
            h.barycentrics=float2(u,v);
#if !defined(DISABLE_ALPHA_TESTING) && !defined(GI1_BRIXELIZER)
            uint mat=g_InstanceBuffer[h.instanceIndex].material_index;
            if (asuint(g_MaterialBuffer[mat].normal_alpha_side.w)!=0 && !AlphaTest(h)) continue;
#endif
            found=true;
            hit=h;
            tmax=d;
            if (anyHit) return true;
		}
		if (ngroup.y <= 0x00FFFFFFu)
		{
			if (stackPtr == 0) break;
			// unpack: the node index gives back both missing fields
			const uint entry = stack[--stackPtr];
			parentNode = entry >> 8;
			const uint parentAddr = parentNode * 5;
			ngroup.x = asuint( g_SWNodes[parentAddr + 1].x );
			ngroup.y = ((entry & 255) << 24) | (asuint( g_SWNodes[parentAddr].w ) >> 24);
		}
	}
	return found;
}
