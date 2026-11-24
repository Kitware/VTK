// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The Slang counterpart of VolumeCellClassification.wgsl, built on SlangKit's classifyCell. The
// pipeline constants keep the WGSL names and are set by their ids.

import slangkit_volume;

[vk::constant_id(0)] const uint TABLE_SIZE = 1024u;
[vk::constant_id(1)] const uint TABLE_LEVELS = 11u;

static const uint ROW = 65536u;

struct Volume
{
    uint   cell_offset;
    uint   cell_count;
    uint   range_offset;
    uint   table_offset;
    uint   function_count;
    uint   padding0;
    uint   padding1;
    uint   padding2;
    float4 range_min;
    float4 range_scale;
};

[vk::binding(0, 0)] StructuredBuffer<Volume>     volumes;
[vk::binding(1, 0)] StructuredBuffer<float2>     ranges;
[vk::binding(2, 0)] StructuredBuffer<float2>     tables;
[vk::binding(3, 0)] RWStructuredBuffer<float2>   cells;

struct VolumeExtremes : IOpacityExtremes
{
    uint offset;

    float2 extremes(uint function, uint level, uint entry)
    {
        return tables[offset + (function * TABLE_LEVELS + level) * TABLE_SIZE + entry];
    }
};

[shader("compute")]
[numthreads(64, 1, 1)]
void classify(uint3 id : SV_DispatchThreadID)
{
    uint index = id.y * ROW + id.x;
    uint cell_total, volume_count, stride;
    cells.GetDimensions(cell_total, stride);
    volumes.GetDimensions(volume_count, stride);
    if (index >= cell_total)
        return;

    float2 result = float2(1.f);
    for (uint v = 0u; v < volume_count; v++)
    {
        Volume volume = volumes[v];
        if (index < volume.cell_offset || index - volume.cell_offset >= volume.cell_count)
            continue;
        uint cell = index - volume.cell_offset;

        result = float2(0.f);
        VolumeExtremes table = { volume.table_offset };
        for (uint f = 0u; f < volume.function_count; f++)
        {
            float2 range = ranges[volume.range_offset + f * volume.cell_count + cell];
            if (range.x > range.y)
            {
                result = float2(1.f);
                break;
            }
            result = max(result, classifyCell(table, f, TABLE_SIZE, range, volume.range_min[f],
                                              volume.range_scale[f]));
        }
        break;
    }
    cells[index] = result;
}
