// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

[vk::binding(0, 0)] Texture2D<float4> fsqTexture;

static const float2 kCorners[4] = { float2(-1.f, -1.f), float2(-1.f, 1.f), float2(1.f, -1.f),
                                    float2(1.f, 1.f) };

[shader("vertex")]
float4 vertexMain(uint vertex_id : SV_VertexID) : SV_Position
{
    return float4(kCorners[vertex_id], 1.f, 1.f);
}

[shader("fragment")]
float4 fragmentMain(float4 position : SV_Position) : SV_Target0
{
    return fsqTexture.Load(int3(int2(uint2(position.xy)), 0));
}
