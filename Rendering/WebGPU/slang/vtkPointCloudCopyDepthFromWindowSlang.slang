// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

[vk::binding(0, 0)] DepthTexture2D           depthTexture;
[vk::binding(1, 0)] RWStructuredBuffer<uint> pointDepthBuffer;

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    uint2 dims;
    depthTexture.GetDimensions(dims.x, dims.y);
    if (id.x >= dims.x || id.y >= dims.y)
        return;
    uint pixelIndex = id.x + id.y * dims.x;
    pointDepthBuffer[pixelIndex] = uint(depthTexture.Load(int3(int2(id.xy), 0)) * 4294967295.f);
}
