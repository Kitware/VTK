// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

struct SceneTransform
{
    float4   viewport;
    float4x4 view;
    float4x4 projection;
    float3x3 normal;
    float4x4 inverted_projection;
    uint     flags;
};

struct FragmentNode
{
    uint  color;
    float depth;
    uint  cellId;
    uint  propId;
    uint  compositeId;
    uint  processId;
    uint  next;
};

// vtkWebGPURenderer sets this from DeepFramebufferMaximumLayersPerPixel.
#ifndef VTK_ABUFFER_MAX_LAYERS
#define VTK_ABUFFER_MAX_LAYERS 16
#endif

static const uint kABufferEnd   = 0xFFFFFFFFu;
static const uint kMaxLayers    = VTK_ABUFFER_MAX_LAYERS;
static const uint kMaxListSteps = 4096u;

[vk::binding(0, 0)] ConstantBuffer<SceneTransform>     scene_transform;
[vk::binding(2, 0)] RWStructuredBuffer<Atomic<uint>> abufferHeads;
[vk::binding(3, 0)] RWStructuredBuffer<FragmentNode> abufferNodes;
// [0] counts the nodes; [1] holds the vtkWebGPUDeepFramebuffer::FrameStatus bits.
[vk::binding(4, 0)] RWStructuredBuffer<Atomic<uint>> abufferCounter;
[vk::binding(0, 1)] DepthTexture2D                   opaqueDepth;

struct ResolveOutput
{
    float4 color : SV_Target0;
    uint4  ids   : SV_Target1;
};

[shader("vertex")]
float4 resolveVertexMain(uint vertexId : SV_VertexID) : SV_Position
{
    float x = float((vertexId & 1u) * 2u) - 1.f;
    float y = float((vertexId >> 1u) * 2u) - 1.f;
    return float4(x, y, 0.f, 1.f);
}

bool before(float depth, uint color, float otherDepth, uint otherColor)
{
    return otherDepth < depth || (otherDepth == depth && otherColor <= color);
}

[shader("fragment")]
ResolveOutput resolveFragmentMain(float4 position : SV_Position)
{
    ResolveOutput output;
    output.color = float4(0.f, 0.f, 0.f, 0.f);
    output.ids   = uint4(0u, 0u, 0u, 0u);

    uint heads, nodes, stride;
    abufferHeads.GetDimensions(heads, stride);
    abufferNodes.GetDimensions(nodes, stride);

    uint2 coord = uint2(position.xy);
    // The row stride the fragments were stored with, which is not the width of the viewport when the
    // renderer covers part of the window or a render pass draws at another size.
    uint  width = abufferCounter[2].load();
    uint  pixel = coord.x + coord.y * width;
    if (coord.x >= width || pixel >= heads)
        discard;
    float opaqueDepthValue = opaqueDepth.Load(int3(int2(coord), 0));

    float depths[kMaxLayers] = {};
    uint  colors[kMaxLayers] = {};
    float nearestDepth     = 3.402823e+38f;
    uint  nearestCell      = 0u;
    uint  nearestProp      = 0u;
    uint  nearestComposite = 0u;
    uint  nearestProcess   = 0u;
    uint  count            = 0u;
    uint  visibleCount     = 0u;
    uint  node             = abufferHeads[pixel].load();
    uint  steps            = 0u;
    while (node != kABufferEnd && node < nodes && steps < kMaxListSteps) {
        steps = steps + 1u;
        float nodeDepth     = abufferNodes[node].depth;
        uint  nodeColor     = abufferNodes[node].color;
        uint  nodeCell      = abufferNodes[node].cellId;
        uint  nodeProp      = abufferNodes[node].propId;
        uint  nodeComposite = abufferNodes[node].compositeId;
        uint  nodeProcess   = abufferNodes[node].processId;
        node                = abufferNodes[node].next;

        if (nodeDepth > opaqueDepthValue)
            continue;
        visibleCount = visibleCount + 1u;

        if (nodeDepth < nearestDepth) {
            nearestDepth     = nodeDepth;
            nearestCell      = nodeCell;
            nearestProp      = nodeProp;
            nearestComposite = nodeComposite;
            nearestProcess   = nodeProcess;
        }

        if (count < kMaxLayers || nodeDepth < depths[kMaxLayers - 1u] ||
            (nodeDepth == depths[kMaxLayers - 1u] && nodeColor < colors[kMaxLayers - 1u])) {
            uint j = count < kMaxLayers ? count : kMaxLayers - 1u;
            while (j != 0u && !before(nodeDepth, nodeColor, depths[j - 1u], colors[j - 1u])) {
                depths[j] = depths[j - 1u];
                colors[j] = colors[j - 1u];
                j         = j - 1u;
            }
            depths[j] = nodeDepth;
            colors[j] = nodeColor;
            if (count < kMaxLayers)
                count = count + 1u;
        }
    }

    // Pixels that lose fragments report it: more visible layers than kept, or a list cut short.
    if (visibleCount > kMaxLayers)
        abufferCounter[1].or(4u);
    if (node != kABufferEnd)
        abufferCounter[1].or(8u);
    if (count == 0u)
        discard;

    float4 accum = float4(0.f, 0.f, 0.f, 0.f);
    for (uint k = count; k != 0u;) {
        k          = k - 1u;
        float4 src = unpackUnorm4x8ToFloat(colors[k]);
        accum = float4(src.rgb * src.a + accum.rgb * (1.f - src.a), src.a + accum.a * (1.f - src.a));
    }

    output.color = accum;
    output.ids   = uint4(nearestCell, nearestProp, nearestComposite, nearestProcess);
    return output;
}
