// Slang side of the C++ <-> Slang layout contract (tests/Contracts.cpp is the C++ side).
// SlangCodegenRegression compiles this file and checks the folded sizeof() constants; the GPU
// parity suite also executes it and compares the values written to gLayout.
#include "cynebyr/CyNebyrShared.slang"

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> gLayout;

[shader("compute")]
[numthreads(1, 1, 1)]
void csLayoutContract()
{
    gLayout[0] = sizeof(GpuFrameConstants);
    gLayout[1] = sizeof(GpuIndirectArgs);
    gLayout[2] = sizeof(GpuLightParticle);
    gLayout[3] = sizeof(GpuTlasInstance);
    gLayout[4] = sizeof(GpuVfxEvent);
    gLayout[5] = sizeof(GpuEventReadbackHeader);
    gLayout[6] = sizeof(GpuFluidGridDesc);
    gLayout[7] = sizeof(GpuFluidSource);
    gLayout[8] = sizeof(GpuVolumeRenderDesc);
    gLayout[9] = sizeof(GpuRenderConstants);
    gLayout[10] = cynPcgHash(12345u);
    gLayout[11] = cynRngU32(42u, 7u, 3u, 2u);
    gLayout[12] = CYN_COUNTER_COUNT;
    gLayout[13] = CYN_BINDING_COUNT;
}
