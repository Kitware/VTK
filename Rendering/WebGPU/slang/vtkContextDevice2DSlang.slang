// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The host sets these per pipeline by id, which survives Slang's renaming.
[vk::constant_id(0)] const float haveTCoords = 0.f;
[vk::constant_id(1)] const float haveLines   = 0.f;

struct CameraUniforms
{
    float4x4 WCDCMatrix;
    float4x4 MCWCMatrix;
};

[vk::binding(0, 0)] ConstantBuffer<CameraUniforms> camera;
[vk::binding(1, 0)] Texture2D<float4>              texture2D;
[vk::binding(2, 0)] SamplerState                   textureSampler;

struct VertexInput
{
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float4 color    : COLOR;
    [[vk::location(2)]] float2 uv       : TEXCOORD;
};

struct VertexOutput
{
    float4 position                        : SV_Position;
    [[vk::location(0)]] float4 vertexColor : VERTEX_COLOR;
    [[vk::location(1)]] float2 tcoord      : TCOORD;
    [[vk::location(2)]] float  ldistance   : LDISTANCE;
};

[shader("vertex")]
VertexOutput ContextDevice2DVertex(VertexInput input)
{
    VertexOutput output = VertexOutput();
    output.vertexColor = input.color;
    if (haveTCoords > 0.f)
        output.tcoord = input.uv;
    if (haveLines > 0.f)
        output.ldistance = input.uv.x;
    float4 vertex   = float4(input.position.x, input.position.y, 0.f, 1.f);
    output.position = mul(camera.WCDCMatrix, mul(camera.MCWCMatrix, vertex));
    return output;
}

struct FragmentOutput
{
    float4 color   : SV_Target0;
    uint4  pick_id : SV_Target1;
};

[shader("fragment")]
FragmentOutput ContextDevice2DFragment(VertexOutput input)
{
    FragmentOutput output;
    float4 finalColor = input.vertexColor;
    if (haveTCoords > 0.f)
        finalColor = texture2D.Sample(textureSampler, input.tcoord) * input.vertexColor;
    output.color   = finalColor;
    output.pick_id = uint4(0u);
    return output;
}
