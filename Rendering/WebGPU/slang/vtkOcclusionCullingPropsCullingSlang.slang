// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

struct Bound
{
    float xMin;
    float xMax;
    float yMin;
    float yMax;
    float zMin;
    float zMax;
};

struct MatrixColumns
{
    float4 col0;
    float4 col1;
    float4 col2;
    float4 col3;
};

[vk::binding(0, 0)] ConstantBuffer<MatrixColumns> mvpMatrix;
[vk::binding(1, 0)] StructuredBuffer<Bound>       inputBounds;
[vk::binding(2, 0)] ConstantBuffer<uint>          inputBoundsCount;
[vk::binding(3, 0)] Texture2D<float4>             hierarchicalZBuffer;

[vk::binding(0, 1)] RWStructuredBuffer<uint>         outputBoundsIndices;
[vk::binding(1, 1)] RWStructuredBuffer<Atomic<uint>> outputBoundsIndicesCount;
[vk::binding(2, 1)] RWStructuredBuffer<uint>         outputBoundsIndicesCulled;
[vk::binding(3, 1)] RWStructuredBuffer<Atomic<uint>> outputBoundsIndicesCulledCount;

bool isOverlappingCamera(float4 boundsCornersClipSpace[8])
{
    bool allInFrontOfCamera = true;
    bool allBehindCamera    = true;
    for (int i = 0; i < 8; i++) {
        bool isPointBehind = boundsCornersClipSpace[i].z < -boundsCornersClipSpace[i].w;
        allBehindCamera    = allBehindCamera && isPointBehind;
        allInFrontOfCamera = allInFrontOfCamera && !isPointBehind;
    }
    return !allBehindCamera && !allInFrontOfCamera;
}

bool isFrustumCulled(float4 boundsCornersClipSpace[8])
{
    bool needsCulling = false;
    for (int coordinateIndex = 0; coordinateIndex < 6; coordinateIndex++) {
        bool oneInside = false;
        for (int cornerIndex = 0; cornerIndex < 8; cornerIndex++) {
            float4 corner = boundsCornersClipSpace[cornerIndex];
            switch (coordinateIndex) {
            case 0:
                oneInside = oneInside || corner.x > -corner.w;
                break;
            case 1:
                oneInside = oneInside || corner.x < corner.w;
                break;
            case 2:
                oneInside = oneInside || corner.y > -corner.w;
                break;
            case 3:
                oneInside = oneInside || corner.y < corner.w;
                break;
            case 4:
                oneInside = oneInside || corner.z > -corner.w;
                break;
            case 5:
                oneInside = oneInside || corner.z < corner.w;
                break;
            default:
                break;
            }
            if (oneInside)
                break;
        }
        if (!oneInside) {
            needsCulling = true;
            break;
        }
    }
    return needsCulling;
}

[shader("compute")]
[numthreads(32, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    uint propIndex = id.x;
    if (propIndex >= inputBoundsCount)
        return;

    Bound    propBounds = inputBounds[propIndex];
    float4x4 mvp = float4x4(mvpMatrix.col0, mvpMatrix.col1, mvpMatrix.col2, mvpMatrix.col3);
    float4   cornersClipSpace[8];
    cornersClipSpace[0] = mul(float4(propBounds.xMin, propBounds.yMin, propBounds.zMin, 1.f), mvp);
    cornersClipSpace[1] = mul(float4(propBounds.xMin, propBounds.yMin, propBounds.zMax, 1.f), mvp);
    cornersClipSpace[2] = mul(float4(propBounds.xMin, propBounds.yMax, propBounds.zMin, 1.f), mvp);
    cornersClipSpace[3] = mul(float4(propBounds.xMin, propBounds.yMax, propBounds.zMax, 1.f), mvp);
    cornersClipSpace[4] = mul(float4(propBounds.xMax, propBounds.yMin, propBounds.zMin, 1.f), mvp);
    cornersClipSpace[5] = mul(float4(propBounds.xMax, propBounds.yMin, propBounds.zMax, 1.f), mvp);
    cornersClipSpace[6] = mul(float4(propBounds.xMax, propBounds.yMax, propBounds.zMin, 1.f), mvp);
    cornersClipSpace[7] = mul(float4(propBounds.xMax, propBounds.yMax, propBounds.zMax, 1.f), mvp);

    float3 cornersScreenSpace[8];
    for (int i = 0; i < 8; i++)
        cornersScreenSpace[i] = cornersClipSpace[i].xyz / cornersClipSpace[i].w;

    float3 screenSpaceMin = cornersScreenSpace[0];
    float3 screenSpaceMax = cornersScreenSpace[0];

    if (isFrustumCulled(cornersClipSpace)) {
        uint notPassedIndex                        = outputBoundsIndicesCulledCount[0].add(1u);
        outputBoundsIndicesCulled[notPassedIndex] = propIndex;
        return;
    }
    if (isOverlappingCamera(cornersClipSpace)) {
        screenSpaceMin = float3(0.f, 0.f, 0.f);
        screenSpaceMax = float3(1.f, 1.f, 0.f);
    } else {
        for (int i = 1; i < 8; i++) {
            screenSpaceMin = min(screenSpaceMin, cornersScreenSpace[i]);
            screenSpaceMax = max(screenSpaceMax, cornersScreenSpace[i]);
        }

        screenSpaceMin = screenSpaceMin * float3(0.5f, 0.5f, 0.5f);
        screenSpaceMin = screenSpaceMin + float3(0.5f, 0.5f, 0.5f);
        screenSpaceMax = screenSpaceMax * float3(0.5f, 0.5f, 0.5f);
        screenSpaceMax = screenSpaceMax + float3(0.5f, 0.5f, 0.5f);

        screenSpaceMin = clamp(screenSpaceMin, float3(0.f), float3(1.f));
        screenSpaceMax = clamp(screenSpaceMax, float3(0.f), float3(1.f));

        screenSpaceMin.y = 1.f - screenSpaceMin.y;
        screenSpaceMax.y = 1.f - screenSpaceMax.y;

        float temp       = screenSpaceMin.y;
        screenSpaceMin.y = screenSpaceMax.y;
        screenSpaceMax.y = temp;
    }

    uint2 mip0Dims;
    uint  levels;
    hierarchicalZBuffer.GetDimensions(0u, mip0Dims.x, mip0Dims.y, levels);
    float2 viewportMin = screenSpaceMin.xy * float2(mip0Dims);
    float2 viewportMax = screenSpaceMax.xy * float2(mip0Dims);

    float bboxWidth  = (viewportMax.x - viewportMin.x) + 1.f;
    float bboxHeight = (viewportMax.y - viewportMin.y) + 1.f;
    bboxWidth        = min(bboxWidth, float(mip0Dims.x));
    bboxHeight       = min(bboxHeight, float(mip0Dims.y));

    float  largestExtent   = max(bboxWidth, bboxHeight);
    int    mipMapLevel     = int(ceil(log2(largestExtent / 2.f)));
    float  scaleDownFactor = pow(2.f, float(mipMapLevel));
    float2 scaledDownDims  = floor(float2(mip0Dims) / scaleDownFactor);

    int2 minScaled = int2(floor(screenSpaceMin.xy * scaledDownDims));
    int2 maxScaled = int2(ceil(screenSpaceMax.xy * scaledDownDims));

    uint2 levelDims;
    hierarchicalZBuffer.GetDimensions(uint(max(mipMapLevel, 0)), levelDims.x, levelDims.y, levels);
    int2 mipMapDims      = int2(levelDims);
    bool onePixelVisible = false;

    int upperX = max(maxScaled.x, minScaled.x + 1);
    int upperY = max(maxScaled.y, minScaled.y + 1);

    for (int y = minScaled.y; y < upperY; y++) {
        for (int x = minScaled.x; x < upperX; x++) {
            float depth = hierarchicalZBuffer.Load(int3(x, y, mipMapLevel)).r;
            if (x >= mipMapDims.x || y >= mipMapDims.x || x < 0 || y < 0) {
                onePixelVisible = true;
                break;
            }
            onePixelVisible = onePixelVisible || depth >= screenSpaceMin.z;
            if (onePixelVisible)
                break;
        }
        if (onePixelVisible)
            break;
    }

    if (onePixelVisible) {
        uint passedIndex                 = outputBoundsIndicesCount[0].add(1u);
        outputBoundsIndices[passedIndex] = propIndex;
    } else {
        uint notPassedIndex                        = outputBoundsIndicesCulledCount[0].add(1u);
        outputBoundsIndicesCulled[notPassedIndex] = propIndex;
    }
}
