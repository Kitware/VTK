// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

[vk::binding(0, 0)] Texture2D<float4>                  inMipmap;
[vk::binding(1, 0)] [format("r32f")] WTexture2D<float> outMipmap;

float depthAt(uint2 texel)
{
    return inMipmap.Load(int3(int2(texel), 0)).r;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    uint2 inputMipLevelDims, targetMipLevelDims;
    inMipmap.GetDimensions(inputMipLevelDims.x, inputMipLevelDims.y);
    outMipmap.GetDimensions(targetMipLevelDims.x, targetMipLevelDims.y);
    if (id.x >= targetMipLevelDims.x || id.y >= targetMipLevelDims.y)
        return;

    uint2 base   = id.xy * 2u;
    float depth1 = depthAt(base + uint2(0u, 0u));
    float depth2 = depthAt(base + uint2(1u, 0u));
    float depth3 = depthAt(base + uint2(0u, 1u));
    float depth4 = depthAt(base + uint2(1u, 1u));

    float outDepth = max(depth1, max(depth2, max(depth3, depth4)));

    bool widthOdd  = (inputMipLevelDims.x & 1u) != 0u;
    bool heightOdd = (inputMipLevelDims.y & 1u) != 0u;

    if (widthOdd) {
        float additionalTexel1 = depthAt(base + uint2(2u, 0u));
        float additionalTexel2 = depthAt(base + uint2(2u, 1u));
        outDepth = max(outDepth, max(additionalTexel1, additionalTexel2));

        if (heightOdd)
            outDepth = max(outDepth, depthAt(base + uint2(2u, 2u)));
    }

    if (heightOdd) {
        float additionalTexel1 = depthAt(base + uint2(0u, 2u));
        float additionalTexel2 = depthAt(base + uint2(1u, 2u));
        outDepth = max(outDepth, max(additionalTexel1, additionalTexel2));
    }

    outMipmap.Store(id.xy, outDepth);
}
