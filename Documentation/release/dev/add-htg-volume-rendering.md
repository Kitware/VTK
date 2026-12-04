# WebGPU volume rendering for vtkHyperTreeGrid and vtkOverlappingAMR

vtkWebGPUHyperTreeGridMapper now renders vtkHyperTreeGrid and
vtkOverlappingAMR volumes on WebGPU by ray marching in a compute shader.
The input is converted to the ExaBricks structures following this paper:

"Ray Tracing Structured AMR Data Using ExaBricks" (IEEE TVCG 27(3), 2021), of Wald et al.

You can now volume-render adaptive HTG and AMR data with
`vtkWebGPUHyperTreeGridMapper` on any WebGPU backend, with optional
masking and per-cell interface clipping for HTG.
