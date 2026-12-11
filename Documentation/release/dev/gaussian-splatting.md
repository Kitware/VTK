# Gaussian splat instancing, depth sorting, and spherical harmonics

`vtkOpenGLPointGaussianMapper` now includes the instanced rendering, depth
sorting, and spherical harmonic color evaluation paths from F3D's
`vtkF3DPointSplatMapper`.

- `UseInstancing` draws a quad per Gaussian without a geometry shader, including
  on WebGL2 for VTK WebAssembly builds. When `Verts` selects a subset of points,
  rendering and picking preserve their original point IDs.
- `UseDepthSorting` sorts Gaussian centers back to front, using compute shaders
  when available and CPU sorting otherwise. Each composite leaf is sorted
  independently; splats from different leaves or actors are not interleaved.
  With instancing enabled, Gaussian attributes remain in textures indexed by
  original point ID. Only four-byte IDs are uploaded when the order changes,
  allowing sorted rendering on WebGL2 without gathering and
  uploading all attributes on camera changes. CPU sorting uses stable radix
  passes on full-precision double depth keys, with point IDs breaking ties.
- Both options default to false and can be enabled together. Instanced sorting
  requires synchronous CPU sorting and ID uploads when the order changes; the
  geometry-shader path can instead sort an index buffer on the GPU.
- To blend splats in sorted draw order, call `renderer->UseOITOff()` to disable
  the renderer's default order-independent transparency and `mapper->EmissiveOff()`
  to disable the mapper's default additive blending. Both default blending modes
  produce results that are independent of draw order.
- `UseKnownArrays` automatically selects either known Gaussian layout:
  - Raw PLY arrays from `vtkPLYReader`: `scale` (logarithmic), `rot` (WXYZ),
    `opacity` (logit), `f_dc`, and optional `f_rest`. The mapper decodes these
    parameters into an internal copy, leaving the original input unchanged.
    Decoded opacity is stored in the alpha of an RGBA `color` array.
    Decoded copies are cached per input leaf until its modification time changes,
    so changing mapper settings does not repeat PLY decoding.
  - Decoded arrays from `vtkSPZReader` or `vtkSplatReader`: `scale` (linear),
    `rotation` (WXYZ), and `color` (unsigned-char RGBA, including opacity),
    with optional named higher-order SH arrays from SPZ.
  Both layouts automatically select anisotropic splats and direct point colors,
  and take opacity from the `color` alpha.
  Each composite leaf is detected independently; a leaf with missing or
  malformed known arrays is reported and skipped. The flag defaults to false;
  when off, callers select decoded arrays through the usual mapper settings.
- Higher-order colors use one unsigned-char array per degree: `sh_degree_1`
  (9 components), `sh_degree_2` (15 components), and `sh_degree_3` (21 components).
  Each tuple stores RGB coefficients in increasing spherical harmonic order `m`.
  For degree `l`, `m` ranges from `-l` to `+l`, identifying the `2l + 1`
  directional basis functions within that degree. Each basis function has
  consecutive red, green, and blue coefficients; for degree 1, the tuple stores
  RGB for `m = -1`, then RGB for `m = 0`, then RGB for `m = +1`.
  Values decode from `[0, 255]` to `[-1, 1]`. In manual mode, select
  these arrays with `SetSHDegree1Array`, `SetSHDegree2Array`, and
  `SetSHDegree3Array`; their defaults are null. Known-array mode automatically
  selects the standard names. Each degree requires all preceding degrees.
  Selected point colors supply the base color; SH does not change opacity.

Synthetic tests validate raw parameter decoding, automatic and manual array
selection, CPU and GPU depth sorting, instanced picking, and spherical harmonic
colors through degree three. Sorting tests cover camera, actor, and input
changes on desktop OpenGL and WebGL2.
