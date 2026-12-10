# WebGPU: fixed-function depth for triangles

The WebGPU polydata mapper no longer writes the fragment depth from its default WGSL shader when
it draws ordinary triangles and coincident topology resolution is off, which is the default. The
shader only copied the rasterized depth, so leaving it to the GPU removes work from every fragment
and lets the depth test run before the fragment shader. Points, lines, hardware selection of
points, order-independent transparency, `vtkCompositePolyDataMapper`, any mapper drawn with
coincident topology resolution on and shaders built from Slang write the depth as before. The
rendered images are unchanged.

## Subclasses that write the fragment depth

A subclass of `vtkWebGPUPolyDataMapper` whose own WGSL assigns `output.frag_depth` for triangles,
for example in an override of `ReplaceFragmentShaderMainEnd`, now has to override the new
protected method `UsesFragmentDepth` and return `true` for those pipelines. Without it the
`FragmentOutput` structure has no `frag_depth` member, the shader does not compile and the
triangles are not drawn.

## Actors that share a mapper

Graphics pipelines are now cached for each actor instead of once per mapper. Two actors that
share a `vtkPolyDataMapper` but need different shaders for the same primitives, for example Phong
and PBR shading, are each drawn with their own. Until now the pipeline built for the last actor
replaced the other one, so both actors were drawn with the same shading. The same holds for actors
that share a `vtkCompositePolyDataMapper`, for example with different point sizes.

A change to the global coincident topology mode or to its offset parameters now also reaches
actors that were already rendered, without having to modify them. Removing the last clipping
plane of a mapper now draws the whole mesh again. Before, the removed plane kept clipping it.
