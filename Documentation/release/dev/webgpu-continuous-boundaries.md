# Continuous surface edges in WebGPU

WebGPU now renders continuous polygon boundaries across hidden tessellation
edges. This removes the small gaps that can make recovered higher-order cell
edges look dashed. Ordinary triangles retain their existing rendering path.

The polygonal and composite mappers cache boundary topology and project it into
screen tiles when geometry, camera, actor, clipping, or edge width changes.
Fragments combine nearby segments before applying edge opacity, including at
joins. Front- and back-facing boundaries remain separate when a curved cell
folds in projection. Dense tiles search the complete cell boundary instead of
dropping segments.

`vtkRecoverGeometryWireframe` now preserves original point identity through
`vtkDataSetAttributes::EDGEFLAG_ORIGINAL_POINT_IDS()` information on its edge-flag
array. This lets the renderer recover adjacency after point duplication without
joining coincident but unrelated surfaces.

Coverage remains inside the rasterized surface. Glyph instances continue to use
their existing edge rendering path. This change does not provide a general
visibility solution for overlapping portions of one cell with the same facing.
