// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

import slangkit_surface;

type_param M : IMaterial;
type_param N : INormalModifier;
type_param O : ISurfaceOutput;
type_param V : IVertexModifier;
type_param H : IShaderHooks;
typealias Default_IMaterial       = HostDrivenMaterial;
typealias Default_INormalModifier = GeometricNormal;
typealias Default_ISurfaceOutput  = StandardOutput;
typealias Default_IVertexModifier = IdentityVertex;
typealias Default_IShaderHooks    = DefaultHooks;

[vk::binding(0, 0)] StructuredBuffer<float>          pointBuffer;
[vk::binding(1, 0)] RWStructuredBuffer<Atomic<uint>> pointDepthBuffer;
[vk::binding(2, 0)] StructuredBuffer<uint>           pointColorBuffer;
[vk::binding(3, 0)] [format("rgba8")] WTexture2D<float4> currentFrameBuffer;
[vk::binding(4, 0)] ConstantBuffer<float4x4>         mvpMatrix;
// Slang has no num_workgroups builtin for WGSL. The mapper uploads the number of workgroups it
// dispatches, which the WGSL shader reads from that builtin.
[vk::binding(5, 0)] ConstantBuffer<uint>             workgroupCount;
[vk::binding(16, 1)] ConstantBuffer<Shading<M, PhongLighting, N, O, V>> shading;
[vk::binding(32, 1)] ConstantBuffer<HookBlock<H>>    hookBlock;

struct PointSurface : ISurfaceSource
{
    float4 color;

    void colors(inout FragmentContext f)
    {
        f.ambientColor = color.rgb;
        f.diffuseColor = color.rgb;
        f.opacity      = color.a;
    }

    SurfaceSample sample(FragmentContext f)
    {
        SurfaceSample s     = surfaceSample(f);
        s.host.ambientColor = float3(0.f);
        return s;
    }

    uint lightCount(SurfaceSample s) { return 0u; }

    LightSample light(uint i, SurfaceSample s) { return LightSample(); }

    float3 ambientRadiance(SurfaceSample s) { return float3(0.f); }
};

bool pointInFrustum(float4 p)
{
    return p.x >= -p.w && p.x <= p.w && p.y >= -p.w && p.y <= p.w && p.z >= -p.w && p.z <= p.w;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void pointCloudRenderEntryPoint(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    currentFrameBuffer.GetDimensions(width, height);
    uint pointCount, pointStride;
    pointBuffer.GetDimensions(pointCount, pointStride);
    uint colorCount, colorStride;
    pointColorBuffer.GetDimensions(colorCount, colorStride);

    // A dispatch has at most 65535 workgroups, so a thread also draws the points that are a
    // multiple of the dispatch's width away from its own.
    uint stride = max(workgroupCount, 1u) * uint(WorkgroupSize().x);
    for (uint pointIndex = id.x; pointIndex * 3u < pointCount; pointIndex += stride)
    {
        float4 color = float4(0.8f, 0.8f, 0.8f, 1.f);
        if (pointIndex < colorCount) {
            uint packed = pointColorBuffer[pointIndex];
            color = float4(float(packed & 0xFFu), float((packed >> 8u) & 0xFFu),
                           float((packed >> 16u) & 0xFFu), float((packed >> 24u) & 0xFFu)) /
                255.f;
        }
        VertexSample v = VertexSample();
        v.position    = float3(pointBuffer[pointIndex * 3u], pointBuffer[pointIndex * 3u + 1u],
                               pointBuffer[pointIndex * 3u + 2u]);
        v.color       = color;
        v.pointId     = pointIndex;
        v.primitiveId = pointIndex;
        v.modelToClip = mvpMatrix;
        VertexContext vc;
        shadeVertex(shading, hookBlock.hooks, v, vc);
        float4 projected = projectVertex(hookBlock.hooks, vc, mul(mvpMatrix, vc.positionMC));
        if (!pointInFrustum(projected))
            continue;
        projected.xyz /= projected.w;
        projected += float4(1.f, 1.f, 1.f, 0.f);
        projected *= float4(0.5f, 0.5f, 0.5f, 1.f);
        projected.x *= float(width);
        projected.y *= float(height);

        FragmentContext f = FragmentContext();
        f.fragCoord   = float4(projected.xy, projected.z, 1.f);
        f.depth       = projected.z;
        f.primitiveId = pointIndex;
        PointSurface source;
        source.color = vc.color;
        SurfaceSample s;
        if (!surfaceCoverage(shading, hookBlock.hooks, source, f, s))
            continue;

        uint pixelIndex     = uint(projected.x) + uint(projected.y) * width;
        uint quantizedDepth = uint(f.depth * pow(2.f, 32.f));
        pointDepthBuffer[pixelIndex].min(quantizedDepth);
        if (pointDepthBuffer[pixelIndex].load() != quantizedDepth)
            continue;

        surfaceShade(shading, hookBlock.hooks, source, f, s);
        currentFrameBuffer.Store(uint2(uint(projected.x), uint(projected.y)), f.color);
    }
}
