// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

[vk::binding(0, 0)] StructuredBuffer<uint> pointDepthBuffer;
[vk::binding(1, 0)] ConstantBuffer<uint>   framebufferWidth;

static const float2 kCorners[4] = { float2(-1.f, -1.f), float2(-1.f, 1.f), float2(1.f, -1.f),
                                    float2(1.f, 1.f) };

[shader("vertex")]
float4 vertexMain(uint vertex_id : SV_VertexID) : SV_Position
{
    return float4(kCorners[vertex_id], 1.f, 1.f);
}

struct FragmentOutput
{
    float depth : SV_Depth;
};

[shader("fragment")]
FragmentOutput fragmentMain(float4 position : SV_Position)
{
    FragmentOutput output;
    uint pixelIndex = uint(position.x) + uint(position.y) * framebufferWidth;
    output.depth    = float(pointDepthBuffer[pixelIndex]) / 4294967295.f;
    return output;
}
