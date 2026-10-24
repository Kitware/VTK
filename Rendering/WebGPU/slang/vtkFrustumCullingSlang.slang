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

[vk::binding(0, 0)] StructuredBuffer<Bound>          inputBounds;
[vk::binding(1, 0)] RWStructuredBuffer<uint>         outputIndices;
[vk::binding(2, 0)] RWStructuredBuffer<Atomic<uint>> outputCount;
[vk::binding(3, 0)] ConstantBuffer<MatrixColumns>    viewProjectionMatrix;

[shader("compute")]
[numthreads(32, 1, 1)]
void frustumCullingEntryPoint(uint3 id : SV_DispatchThreadID)
{
    uint objectIndex = id.x;
    uint count, stride;
    inputBounds.GetDimensions(count, stride);
    if (objectIndex >= count)
        return;

    Bound    bound = inputBounds[objectIndex];
    float4x4 viewProjection =
        float4x4(viewProjectionMatrix.col0, viewProjectionMatrix.col1, viewProjectionMatrix.col2,
                 viewProjectionMatrix.col3);
    float4 cornersCS[8];
    cornersCS[0] = mul(float4(bound.xMin, bound.yMin, bound.zMin, 1.f), viewProjection);
    cornersCS[1] = mul(float4(bound.xMin, bound.yMin, bound.zMax, 1.f), viewProjection);
    cornersCS[2] = mul(float4(bound.xMin, bound.yMax, bound.zMin, 1.f), viewProjection);
    cornersCS[3] = mul(float4(bound.xMin, bound.yMax, bound.zMax, 1.f), viewProjection);
    cornersCS[4] = mul(float4(bound.xMax, bound.yMin, bound.zMin, 1.f), viewProjection);
    cornersCS[5] = mul(float4(bound.xMax, bound.yMin, bound.zMax, 1.f), viewProjection);
    cornersCS[6] = mul(float4(bound.xMax, bound.yMax, bound.zMin, 1.f), viewProjection);
    cornersCS[7] = mul(float4(bound.xMax, bound.yMax, bound.zMax, 1.f), viewProjection);

    bool needsCulling = false;
    for (int coordinateIndex = 0; coordinateIndex < 6; coordinateIndex++) {
        bool oneInside = false;
        for (int cornerIndex = 0; cornerIndex < 8; cornerIndex++) {
            float4 corner = cornersCS[cornerIndex];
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
                oneInside = oneInside || corner.z > 0.f;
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

    if (!needsCulling) {
        uint outputIndex           = outputCount[0].add(1u);
        outputIndices[outputIndex] = objectIndex;
    }
}
