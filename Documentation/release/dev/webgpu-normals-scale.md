## WebGPU: surfaces with very large coordinates are lit

The WebGPU backend computes the normals of a surface that has none from its triangles. For
coordinates around 1e20, squaring the edges of a triangle overflowed single precision, so the
normals were not numbers and the surface was not drawn. The edges are now scaled before they are
normalized, in the WGSL and Slang shaders.
