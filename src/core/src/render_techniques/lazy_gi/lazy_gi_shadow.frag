// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
//
// The holes of alpha tested surfaces let the sun through.

#define USE_INLINE_RT 0
#include "lazy_gi_shared.h"
#include "lazy_gi_shadow.hlsl"

void main(ShadowParams params)
{
    if (params.material != LAZYGI_INVALID)
    {
        MaterialAlpha mask = MakeMaterialAlpha(g_MaterialBuffer[params.material], params.uv);
        if (mask.alpha <= 0.5f)
        {
            discard;
        }
    }
}
