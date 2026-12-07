# Continuous surface edges in WebGPU

WebGPU now renders continuous polygon boundaries across hidden tessellation
edges. This removes the small gaps that can make recovered higher-order cell
edges look dashed. Triangles and polygons without explicitly hidden edges retain
their existing rendering path and do not allocate boundary projection buffers.

The polygonal and composite mappers cache boundary topology and project it into
screen tiles when geometry, camera, actor, clipping, or edge width changes.
Fragments combine nearby segments before applying edge opacity, including at
joins. Front- and back-facing boundaries remain separate when a curved cell
folds in projection. Dense tiles search the complete cell boundary instead of
dropping segments. This search is limited to patches with at most 256 boundary
segments, enough for a quad through six levels of subdivision. Larger patches
retain their existing triangle-local edges. If buffer sizes or per-stage storage
bindings exceed device limits, the mapper warns once for that geometry and
layout and falls back to triangle-local edges while continuing to render the
surface. Continuous boundaries add one storage buffer to the vertex stage and
one to the fragment stage, so a mapper without clipping planes fits the eight
storage buffers per stage that WebGPU guarantees. The binding check reserves room
for image-based lighting and for the largest topology layout. A layout change
that fits the device can restore continuous coverage.

`vtkRecoverGeometryWireframe` and `vtkGeometryFilterDispatcher` have a new
`PreserveOriginalPointIds` option, off by default. When on, the recovered
wireframe keeps the original identity of the points it duplicates, in a point
array named by `vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS()` information
on the edge-flag array. In `vtkGeometryFilterDispatcher` it covers the recovered
wireframe of subdivided nonlinear cells. The renderer then recovers adjacency
without joining coincident but unrelated surfaces. Without it, boundaries still
render, but they can break where the filter duplicated points.

Coverage remains inside the rasterized surface. Glyph instances continue to use
their existing edge rendering path, and so do actors shaded with the Slang
surface shader, which draws triangle-local edges. This change does not provide a general
visibility solution for overlapping portions of one cell with the same facing.
