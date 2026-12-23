// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

[vk::binding(0, 0)] StructuredBuffer<uint>    connectivity;
[vk::binding(1, 0)] StructuredBuffer<uint>    offsets;
[vk::binding(2, 0)] StructuredBuffer<uint>    primitive_counts;
[vk::binding(3, 0)] ConstantBuffer<uint>      cell_id_offset;
[vk::binding(4, 0)] RWStructuredBuffer<uint>  out_connectivity;
[vk::binding(5, 0)] RWStructuredBuffer<uint>  cell_ids;
[vk::binding(6, 0)] RWStructuredBuffer<float> edge_array;
[vk::binding(7, 0)] StructuredBuffer<float>   point_coordinates;
// Flags read by polygon_to_triangle and polygon_edges_to_lines, in one buffer because the pass
// already binds eight storage buffers, the most that WebGPU guarantees per shader stage.
//   [0]         n, the number of cells that have a strip flag
//   [1, 1 + n)  per cell, non-zero when the cell is a triangle strip
//   [1 + n, ..) per point, non-zero when the polygon edge that starts at the point is visible.
//               Absent when there are no edge flags.
[vk::binding(8, 0)] StructuredBuffer<uint>    topology_flags;

static const uint kMaxPoly = 32u;

bool getCellId(uint3 workgroup_id, uint local_invocation_index, out uint cell_id)
{
    uint workgroup_index = workgroup_id.x + workgroup_id.y * VTK_MAX_WORKGROUPS_PER_DIMENSION +
        workgroup_id.z * VTK_MAX_WORKGROUPS_PER_DIMENSION * VTK_MAX_WORKGROUPS_PER_DIMENSION;
    cell_id = workgroup_index * 64u + local_invocation_index;
    uint count, stride;
    offsets.GetDimensions(count, stride);
    return cell_id < count - 1u;
}

bool isTriangleStrip(uint cell_id)
{
    return cell_id < topology_flags[0] && topology_flags[1u + cell_id] != 0u;
}

bool edgeVisible(uint point_id)
{
    uint count, stride;
    topology_flags.GetDimensions(count, stride);
    uint index = 1u + topology_flags[0] + point_id;
    return index >= count || topology_flags[index] != 0u;
}

uint visibleEdgeMask(uint p0, uint p1, uint p2)
{
    return (edgeVisible(p0) ? 1u : 0u) | (edgeVisible(p1) ? 2u : 0u) | (edgeVisible(p2) ? 4u : 0u);
}

float3 pointAt(uint id)
{
    return float3(point_coordinates[3u * id], point_coordinates[3u * id + 1u],
                  point_coordinates[3u * id + 2u]);
}

uint boundaryMask(uint a, uint b, uint c, uint m)
{
    uint mask = 0u;
    uint dab  = (b + m - a) % m;
    uint dbc  = (c + m - b) % m;
    uint dca  = (a + m - c) % m;
    if (dab == 1u || dab == m - 1u)
        mask = mask | 1u;
    if (dbc == 1u || dbc == m - 1u)
        mask = mask | 2u;
    if (dca == 1u || dca == m - 1u)
        mask = mask | 4u;
    return mask;
}

void writeTriangle(uint triangle_id, uint cell_id, float mask, uint p0, uint p1, uint p2,
                   inout uint output_offset)
{
    edge_array[triangle_id]           = mask;
    cell_ids[triangle_id]             = cell_id + cell_id_offset;
    out_connectivity[output_offset++] = p0;
    out_connectivity[output_offset++] = p1;
    out_connectivity[output_offset++] = p2;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void polygon_to_triangle(uint3 workgroup_id : SV_GroupID, uint local_invocation_index : SV_GroupIndex)
{
    uint cell_id;
    if (!getCellId(workgroup_id, local_invocation_index, cell_id))
        return;

    uint num_triangles_per_cell = primitive_counts[cell_id + 1u] - primitive_counts[cell_id];
    uint output_offset          = primitive_counts[cell_id] * 3u;
    uint input_offset           = offsets[cell_id];
    if (isTriangleStrip(cell_id)) {
        for (uint i = 0u; i < num_triangles_per_cell; i++) {
            writeTriangle(primitive_counts[cell_id] + i, cell_id, 7.0f,
                          connectivity[input_offset + i],
                          connectivity[input_offset + i + 1u + (i % 2u)],
                          connectivity[input_offset + i + 1u + ((i + 1u) % 2u)], output_offset);
        }
        return;
    }
    uint cell_size = num_triangles_per_cell + 2u;

    if (cell_size <= 4u || cell_size > kMaxPoly) {
        for (uint i = 0u; i < num_triangles_per_cell; i++) {
            uint mask = 2u;
            if (i == 0u)
                mask = mask | 1u;
            if (i == num_triangles_per_cell - 1u)
                mask = mask | 4u;
            uint p0 = connectivity[input_offset];
            uint p1 = connectivity[input_offset + i + 1u];
            uint p2 = connectivity[input_offset + i + 2u];
            writeTriangle(primitive_counts[cell_id] + i, cell_id,
                          float(mask & visibleEdgeMask(p0, p1, p2)), p0, p1, p2, output_offset);
        }
        return;
    }

    uint ring[kMaxPoly] = {};
    uint m              = 0u;
    for (uint i = 0u; i < cell_size; i++) {
        float3 pi   = pointAt(connectivity[input_offset + i]);
        bool   keep = true;
        if (m > 0u) {
            float3 pk = pointAt(connectivity[input_offset + ring[m - 1u]]);
            if (pi.x == pk.x && pi.y == pk.y && pi.z == pk.z)
                keep = false;
        }
        if (keep) {
            ring[m] = i;
            m       = m + 1u;
        }
    }
    // closing_run is the local index where the vertices coincident with the first one begin.
    uint closing_run = cell_size;
    if (m >= 2u) {
        float3 pf = pointAt(connectivity[input_offset + ring[0]]);
        float3 pl = pointAt(connectivity[input_offset + ring[m - 1u]]);
        if (pf.x == pl.x && pf.y == pl.y && pf.z == pl.z) {
            closing_run = ring[m - 1u];
            m           = m - 1u;
        }
    }
    // An edge takes its flag from the point it starts at. The vertices dropped after ring[k]
    // coincide with it, so the edge to the next distinct vertex, or to the closing run, starts at
    // the last of them. edge_flag_points[k] is the id of that point.
    uint edge_flag_points[kMaxPoly] = {};
    for (uint k = 0u; k < m; k++) {
        uint next_start = closing_run;
        if (k + 1u < m)
            next_start = ring[k + 1u];
        edge_flag_points[k] = connectivity[input_offset + next_start - 1u];
    }

    uint tris_emitted    = 0u;
    uint total_triangles = num_triangles_per_cell;

    if (m >= 3u) {
        uint nxt[kMaxPoly] = {};
        uint prv[kMaxPoly] = {};
        for (uint i = 0u; i < m; i++) {
            nxt[i] = (i + 1u) % m;
            prv[i] = (i + m - 1u) % m;
        }

        float3 normal = float3(0.f, 0.f, 0.f);
        {
            float3 pp = pointAt(connectivity[input_offset + ring[m - 1u]]);
            for (uint i = 0u; i < m; i++) {
                float3 p = pointAt(connectivity[input_offset + ring[i]]);
                normal.x += (pp.y - p.y) * (pp.z + p.z);
                normal.y += (pp.z - p.z) * (pp.x + p.x);
                normal.z += (pp.x - p.x) * (pp.y + p.y);
                pp = p;
            }
        }

        uint remaining = m;
        uint cur       = 1u % m;
        uint guard     = 0u;
        uint guard_max = 2u * m;

        while (remaining > 3u && guard < guard_max) {
            uint   a     = prv[cur];
            uint   b     = cur;
            uint   c     = nxt[cur];
            uint   pa_id = connectivity[input_offset + ring[a]];
            uint   pb_id = connectivity[input_offset + ring[b]];
            uint   pc_id = connectivity[input_offset + ring[c]];
            float3 pa    = pointAt(pa_id);
            float3 pb    = pointAt(pb_id);
            float3 pc    = pointAt(pc_id);

            float3 cross_b = cross(pb - pa, pc - pb);
            bool   is_ear  = dot(cross_b, normal) > 0.f;

            if (is_ear) {
                uint q = nxt[c];
                while (q != a) {
                    float3 pq = pointAt(connectivity[input_offset + ring[q]]);
                    float  s1 = dot(cross(pb - pa, pq - pa), normal);
                    float  s2 = dot(cross(pc - pb, pq - pb), normal);
                    float  s3 = dot(cross(pa - pc, pq - pc), normal);
                    if (s1 > 0.f && s2 > 0.f && s3 > 0.f) {
                        is_ear = false;
                        break;
                    }
                    q = nxt[q];
                }
            }

            if (is_ear) {
                writeTriangle(primitive_counts[cell_id] + tris_emitted, cell_id,
                              float(boundaryMask(a, b, c, m) &
                                    visibleEdgeMask(edge_flag_points[a], edge_flag_points[b],
                                                    edge_flag_points[c])),
                              pa_id, pb_id, pc_id, output_offset);
                tris_emitted++;
                nxt[a] = c;
                prv[c] = a;
                cur    = c;
                remaining--;
                guard = 0u;
            } else {
                cur = nxt[cur];
                guard++;
            }
        }

        if (remaining == 3u) {
            uint b     = cur;
            uint a     = prv[cur];
            uint c     = nxt[cur];
            uint pa_id = connectivity[input_offset + ring[a]];
            uint pb_id = connectivity[input_offset + ring[b]];
            uint pc_id = connectivity[input_offset + ring[c]];
            writeTriangle(primitive_counts[cell_id] + tris_emitted, cell_id,
                          float(boundaryMask(a, b, c, m) &
                                visibleEdgeMask(edge_flag_points[a], edge_flag_points[b],
                                                edge_flag_points[c])),
                          pa_id, pb_id, pc_id, output_offset);
            tris_emitted++;
        }
    }

    uint filler_pid = connectivity[input_offset];
    while (tris_emitted < total_triangles) {
        writeTriangle(primitive_counts[cell_id] + tris_emitted, cell_id, 0.f, filler_pid,
                      filler_pid, filler_pid, output_offset);
        tris_emitted++;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void poly_line_to_line(uint3 workgroup_id : SV_GroupID, uint local_invocation_index : SV_GroupIndex)
{
    uint cell_id;
    if (!getCellId(workgroup_id, local_invocation_index, cell_id))
        return;

    uint num_lines_per_cell = primitive_counts[cell_id + 1u] - primitive_counts[cell_id];
    uint output_offset      = primitive_counts[cell_id] * 2u;
    uint input_offset       = offsets[cell_id];
    for (uint i = 0u; i < num_lines_per_cell; i++) {
        cell_ids[primitive_counts[cell_id] + i] = cell_id + cell_id_offset;
        out_connectivity[output_offset++]       = connectivity[input_offset + i];
        out_connectivity[output_offset++]       = connectivity[input_offset + i + 1u];
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void poly_vertex_to_vertex(uint3 workgroup_id : SV_GroupID, uint local_invocation_index : SV_GroupIndex)
{
    uint cell_id;
    if (!getCellId(workgroup_id, local_invocation_index, cell_id))
        return;

    uint num_vertices_per_cell = primitive_counts[cell_id + 1u] - primitive_counts[cell_id];
    uint output_offset         = primitive_counts[cell_id];
    uint input_offset          = offsets[cell_id];
    for (uint i = 0u; i < num_vertices_per_cell; i++) {
        cell_ids[primitive_counts[cell_id] + i] = cell_id + cell_id_offset;
        out_connectivity[output_offset++]       = connectivity[input_offset + i];
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void polygon_edges_to_lines(uint3 workgroup_id : SV_GroupID, uint local_invocation_index : SV_GroupIndex)
{
    uint cell_id;
    if (!getCellId(workgroup_id, local_invocation_index, cell_id))
        return;

    uint num_points      = offsets[cell_id + 1u] - offsets[cell_id];
    uint line_segment_id = primitive_counts[cell_id];
    uint output_offset   = primitive_counts[cell_id] * 2u;
    uint input_offset    = offsets[cell_id];
    if (isTriangleStrip(cell_id)) {
        uint cell_size = offsets[cell_id + 1u] - input_offset;
        if (cell_size < 3u)
            return;
        out_connectivity[output_offset++]   = connectivity[input_offset];
        out_connectivity[output_offset++]   = connectivity[input_offset + 1u];
        cell_ids[primitive_counts[cell_id]] = cell_id + cell_id_offset;
        for (uint i = 0u; i < cell_size - 2u; i++) {
            out_connectivity[output_offset++] = connectivity[input_offset + i];
            out_connectivity[output_offset++] = connectivity[input_offset + i + 2u];
            out_connectivity[output_offset++] = connectivity[input_offset + i + 1u];
            out_connectivity[output_offset++] = connectivity[input_offset + i + 2u];
            cell_ids[primitive_counts[cell_id] + 1u + 2u * i] = cell_id + cell_id_offset;
            cell_ids[primitive_counts[cell_id] + 2u + 2u * i] = cell_id + cell_id_offset;
        }
        return;
    }
    for (uint i = 0u; i < num_points; i++) {
        uint p0 = connectivity[input_offset + i];
        uint p1 = connectivity[input_offset + (i + 1u) % num_points];
        if (num_points < 2u || !edgeVisible(p0))
            continue;
        cell_ids[line_segment_id++]       = cell_id + cell_id_offset;
        out_connectivity[output_offset++] = p0;
        out_connectivity[output_offset++] = p1;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cell_to_points(uint3 workgroup_id : SV_GroupID, uint local_invocation_index : SV_GroupIndex)
{
    uint cell_id;
    if (!getCellId(workgroup_id, local_invocation_index, cell_id))
        return;

    uint num_vertices_per_cell = primitive_counts[cell_id + 1u] - primitive_counts[cell_id];
    uint output_offset         = primitive_counts[cell_id];
    uint input_offset          = offsets[cell_id];
    for (uint i = 0u; i < num_vertices_per_cell; i++) {
        cell_ids[primitive_counts[cell_id] + i] = cell_id + cell_id_offset;
        out_connectivity[output_offset++]       = connectivity[input_offset + i];
    }
}
