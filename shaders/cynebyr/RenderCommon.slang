// What the fragments of sprites, ribbons and meshes share: the texture of their material, the fade near the opaque
// surfaces, and the colour as the blend state wants it.
#pragma once

#include "cynebyr/ParticleRuntime.slang"

// RGBA of the texture of the material at `uv`, not multiplied by its opacity; `without` when it has none.
float4 cynMaterial(float2 uv, float4 without)
{
#if CYN_BINDLESS
    uint4 params = gRender.params;
    if (params.z != 0u)
        return gCynSampled4[params.z - 1u].Sample(gCynSamplers[params.w], uv);
#endif
    return without;
}

// Reversed-Z infinite depth buffer: 0 behind an opaque surface, 1 from `softness` in front of it on.
float cynSoftParticleFade(float4 svPosition, float viewDepth, float softness)
{
#if CYN_USE_DEPTH
    // viewport.w = 0: no depth bound, never touch gDepth then.
    if (gRender.viewport.w <= 0.0)
        return 1.0;
    float scene = gDepth.Load(int3(int2(svPosition.xy), 0));
    float gap = (scene > 0.0 ? gRender.viewport.z / scene : 1e30) - viewDepth;
    float k = softness * gRender.viewport.w;
    if (k <= 0.0)
        return gap >= 0.0 ? 1.0 : 0.0;
    return cynClamp01(gap / k);
#else
    return 1.0;
#endif
}

// Premultiplied by its opacity, unless the blend state does it (CYN_RENDER_FLAG_STRAIGHT_ALPHA).
float4 cynFragment(float3 color, float alpha)
{
    bool straight = (gRender.params.y & CYN_RENDER_FLAG_STRAIGHT_ALPHA) != 0u;
    return float4(straight ? color : color * alpha, alpha);
}
