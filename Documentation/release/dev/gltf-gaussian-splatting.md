# GLTF KHR_gaussian_splatting support

`vtkGLTFDocumentLoader` now reads the `KHR_gaussian_splatting` primitive extension properties
(`kernel`, `colorSpace`, `projection` and `sortingMethod`) into
`Primitive::Extensions::KHRGaussianSplattingMetaData`. The splat attributes are available in the
point data of the primitive geometry.

`vtkGLTFImporter` renders these primitives with a `vtkPointGaussianMapper`.
The importer converts degree-zero spherical harmonics (SH) to base RGB colors
and packs the optional degree-one through degree-three coefficients into
`sh_degree_1`, `sh_degree_2`, and `sh_degree_3` arrays for view-dependent colors.
The original glTF coefficient arrays remain available in point data.
The SH array selectors are available on `vtkPointGaussianMapper`, allowing
importers to configure these colors without depending on the OpenGL backend.

`vtkGLTFReader` provides the same arrays, ready to use with `vtkPointGaussianMapper`.
The base colors are the active scalars, named `color`. If the file also has a
`COLOR_0` attribute, it is kept as a separate array.
By default, the reader applies node transforms to the points but not to the splat
rotations, scales, and SH coefficients. To render splats correctly, turn
`ApplyDeformationsToGeometry` off and use the `globalTransform` field data array as
the user matrix of the actor.

A rendering test imports `hornedlizard_small_d3.glb`, converted from the SPZ
sample with splat-transform, and verifies that each higher SH degree affects
the rendered colors.

Apply depth sorting or order-independent translucency for correct transparent rendering.
