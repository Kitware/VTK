// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Screen-space ambient occlusion of vtkWebGPUSSAOPass. occlusionMain computes the occlusion of
// each pixel from the depth buffer of the render window: the position of the pixel in view
// coordinates is unprojected from its depth, and its normal is reconstructed from its neighbors.
// combineMain multiplies the color of the renderer with the occlusion, blurred or not.

struct SSAOParameters
{
    // The rows of the projection matrix of the camera (depth from 0 to 1) and of its inverse,
    // applied with dot products so that no matrix convention is involved.
    float4 projection[4];
    float4 inverseProjection[4];
    // Origin from the top left of the render window and size of the viewport, in pixels.
    float4 viewport;
    // Radius, bias, intensity scale and intensity shift.
    float4 settings;
    // Number of samples of the kernel, whether the projection is parallel, whether to blur.
    uint4 options;
};

[vk::binding(0, 0)] DepthTexture2D                depthTexture;
[vk::binding(1, 0)] ConstantBuffer<SSAOParameters> parameters;
[vk::binding(2, 0)] StructuredBuffer<float4>      kernel;
[vk::binding(3, 0)] Texture2D<float4>             colorTexture;
[vk::binding(4, 0)] Texture2D<float4>             occlusionTexture;

static const float2 kCorners[3] = { float2(-1.f, -1.f), float2(3.f, -1.f), float2(-1.f, 3.f) };

[shader("vertex")]
float4 vertexMain(uint vertexId : SV_VertexID) : SV_Position
{
    return float4(kCorners[vertexId], 0.f, 1.f);
}

float4 transformRows(float4 rows[4], float4 v)
{
    return float4(dot(rows[0], v), dot(rows[1], v), dot(rows[2], v), dot(rows[3], v));
}

bool inViewport(int2 pixel)
{
    const float2 p = float2(pixel);
    return all(p >= parameters.viewport.xy) &&
        all(p < parameters.viewport.xy + parameters.viewport.zw);
}

float loadDepth(int2 pixel)
{
    return depthTexture.Load(int3(pixel, 0));
}

// Position in view coordinates of the center of a pixel at a depth.
float3 viewPosition(int2 pixel, float depth)
{
    const float2 uv = (float2(pixel) + 0.5f - parameters.viewport.xy) / parameters.viewport.zw;
    const float4 ndc = float4(2.f * uv.x - 1.f, 1.f - 2.f * uv.y, depth, 1.f);
    const float4 view = transformRows(parameters.inverseProjection, ndc);
    return view.xyz / view.w;
}

bool isGeometry(float depth)
{
    return depth > 0.f && depth < 1.f;
}

// Of the differences of position with the two neighbors along an axis, the one with the
// smallest depth difference, so that the normal of an edge is that of the surface of the pixel.
float3 positionDelta(int2 pixel, float3 center, int2 step)
{
    const int2 after = pixel + step;
    const int2 before = pixel - step;
    const float afterDepth = inViewport(after) ? loadDepth(after) : 1.f;
    const float beforeDepth = inViewport(before) ? loadDepth(before) : 1.f;
    const bool hasAfter = isGeometry(afterDepth);
    const bool hasBefore = isGeometry(beforeDepth);
    if (!hasAfter && !hasBefore)
    {
        return float3(0.f);
    }
    const float3 afterDelta = hasAfter ? viewPosition(after, afterDepth) - center : float3(0.f);
    const float3 beforeDelta = hasBefore ? center - viewPosition(before, beforeDepth) : float3(0.f);
    if (!hasBefore || (hasAfter && abs(afterDelta.z) < abs(beforeDelta.z)))
    {
        return afterDelta;
    }
    return beforeDelta;
}

// Interleaved gradient noise (Jimenez 2014): the rotation of the kernel at a pixel.
float noiseAngle(int2 pixel)
{
    const float2 p = float2(pixel);
    return 6.283185f * frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

[shader("fragment")]
float4 occlusionMain(float4 position : SV_Position) : SV_Target0
{
    const int2 pixel = int2(position.xy);
    const float depth = loadDepth(pixel);
    if (!isGeometry(depth))
    {
        return float4(1.f);
    }
    const float3 center = viewPosition(pixel, depth);
    float3 normal = cross(positionDelta(pixel, center, int2(1, 0)),
        positionDelta(pixel, center, int2(0, 1)));
    if (dot(normal, normal) == 0.f)
    {
        return float4(1.f);
    }
    normal = normalize(normal);
    // Toward the camera.
    const float3 toCamera = parameters.options.y != 0u ? float3(0.f, 0.f, 1.f) : -center;
    if (dot(normal, toCamera) < 0.f)
    {
        normal = -normal;
    }

    const float angle = noiseAngle(pixel);
    const float3 randomVector = float3(cos(angle), sin(angle), 0.f);
    const float3 tangent = normalize(randomVector - normal * dot(randomVector, normal));
    const float3 bitangent = cross(normal, tangent);

    const float radius = parameters.settings.x;
    const float bias = parameters.settings.y;
    const uint kernelSize = parameters.options.x;
    float occlusion = 0.f;
    for (uint i = 0u; i < kernelSize; i++)
    {
        const float3 offset = kernel[i].xyz;
        const float3 sampleView =
            center + (tangent * offset.x + bitangent * offset.y + normal * offset.z) * radius;
        const float4 clip = transformRows(parameters.projection, float4(sampleView, 1.f));
        const float2 ndc = clip.xy / clip.w;
        const float2 uv = float2(0.5f * ndc.x + 0.5f, 0.5f - 0.5f * ndc.y);
        const int2 samplePixel = int2(floor(parameters.viewport.xy + uv * parameters.viewport.zw));
        if (!inViewport(samplePixel))
        {
            continue;
        }
        const float sampleDepth = loadDepth(samplePixel);
        if (!isGeometry(sampleDepth))
        {
            continue;
        }
        const float sceneZ = viewPosition(samplePixel, sampleDepth).z;
        const float rangeCheck = smoothstep(0.f, 1.f, radius / abs(center.z - sceneZ));
        occlusion += (sceneZ >= sampleView.z + bias ? 1.f : 0.f) * rangeCheck;
    }
    occlusion = occlusion / float(kernelSize);
    const float ambient =
        1.f - clamp((occlusion - parameters.settings.w) * parameters.settings.z, 0.f, 1.f);
    return float4(ambient, ambient, ambient, 1.f);
}

float loadOcclusion(int2 pixel)
{
    const float2 low = parameters.viewport.xy;
    const float2 high = parameters.viewport.xy + parameters.viewport.zw - 1.f;
    const int2 clamped = int2(clamp(float2(pixel), low, high));
    return occlusionTexture.Load(int3(clamped, 0)).r;
}

[shader("fragment")]
float4 combineMain(float4 position : SV_Position) : SV_Target0
{
    const int2 pixel = int2(position.xy);
    const float4 color = colorTexture.Load(int3(pixel, 0));
    float ambient = loadOcclusion(pixel);
    // Blur the occlusion of the geometry only, so that it does not spill over the background.
    if (parameters.options.z != 0u && isGeometry(loadDepth(pixel)))
    {
        // The 3x3 Gaussian kernel of the OpenGL implementation.
        ambient = 0.195346f * ambient +
            0.077847f * (loadOcclusion(pixel + int2(-1, -1)) + loadOcclusion(pixel + int2(-1, 1)) +
                loadOcclusion(pixel + int2(1, -1)) + loadOcclusion(pixel + int2(1, 1))) +
            0.123317f * (loadOcclusion(pixel + int2(-1, 0)) + loadOcclusion(pixel + int2(1, 0)) +
                loadOcclusion(pixel + int2(0, -1)) + loadOcclusion(pixel + int2(0, 1)));
    }
    return float4(color.rgb * ambient, color.a);
}
