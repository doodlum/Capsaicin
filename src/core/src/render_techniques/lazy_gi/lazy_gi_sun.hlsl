// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.

#ifndef LAZY_GI_SUN_HLSL
#define LAZY_GI_SUN_HLSL

// Where a point lies in a cascade of the sun's shadow map: x and y from -1 to 1, z 1 nearest the sun
float3 LazyGISunPosition(LazyGIConstants constants, uint cascade, float3 position)
{
    float4 window = constants.sun_window[cascade];
    float2 across = float2(dot(position, constants.sun_right.xyz), dot(position, constants.sun_up.xyz)) - window.xy;
    float towards = dot(position - constants.eye.xyz, constants.sun_direction.xyz);
    return float3(across / window.z, saturate(0.5f + 0.5f * towards / LAZYGI_SUN_RANGE));
}

#endif // LAZY_GI_SUN_HLSL
