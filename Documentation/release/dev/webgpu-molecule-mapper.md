# WebGPU: molecules are drawn as ray-cast impostors

`vtkMoleculeMapper` draws a molecule by building glyph data sets on the CPU,
one sphere per atom and one cylinder per bond, and it builds them again
whenever the molecule or a setting such as the radius scale changes. With the
WebGPU backend the molecule is now kept in buffers on the device, and a
fragment shader intersects the view ray with each sphere and cylinder. Atoms
and bonds are exact at every zoom, and changing a setting writes one small
uniform block.

The work is done by `vtkWebGPUMoleculeMapper`, in the new
`VTK::DomainsChemistryWebGPU` module. It overrides `vtkMoleculeMapper` through
the object factory, as `VTK::DomainsChemistryOpenGL2` does for OpenGL:

```cmake
find_package(VTK REQUIRED COMPONENTS
  DomainsChemistry
  DomainsChemistryWebGPU
  RenderingWebGPU)
```

Code that creates a `vtkMoleculeMapper` does not change.

## What the mapper does

- Atoms are one instanced draw call and bonds are another, with no vertex
  buffers. The vertex shader reads positions, radii, colors and bonds from
  storage buffers and places a proxy around each sphere or cylinder, two
  triangles per atom and four per bond.
- Each fragment writes the depth of the point its ray hits, so atoms and bonds
  intersect each other and the rest of the scene per pixel, with perspective
  and parallel cameras, with or without a view shear, including a camera
  inside an atom.
- The radius type, the radius scale, the bond radius, the color modes,
  multi-cylinder bonds, ghost atoms, the lattice and the ids of
  `GetSelectedAtomsAndBonds()` behave as in `vtkMoleculeMapper`.
- A translucent molecule goes through the order independent transparency of
  the renderer, and shows the far side of each atom and bond through its near
  side. The property of the actor culls either side, as it does for a surface.
- With `vtkRenderer::SetUseShadows(true)`, opaque atoms and bonds cast shadows,
  ray cast from each light into its shadow map, and atoms and bonds receive
  the shadows of the scene. A translucent molecule casts none.
- The shaders are written in Slang on top of SlangKit's surface shading. A
  `vtkWebGPUShaderProperty` can replace the material, the lighting model, the
  vertex modifier and the shader hooks of a molecule as it does for a surface.
  A vertex modifier and the vertex and position hooks see each atom as a
  point, and the bonds follow the atoms they move. A clip hook that turns down
  the near side of an atom or a bond leaves its far side to show.

When the molecule changes, each buffer is uploaded again only if its content
differs. A step of a trajectory, where the atoms move and nothing else
changes, uploads the positions alone.

The impostors need a VTK built with `VTK_USE_SLANG`. A WebGPU build without
Slang draws molecules as before, with the glyphs of `vtkMoleculeMapper`.

## Measurements

These are frame times of a synthetic molecule, atoms on a jittered grid with
ball and stick settings, in a 1000 x 1000 window on an NVIDIA RTX A5000. WebGPU
ran on a Release build of Dawn over Vulkan and OpenGL ran through EGL on the
same GPU. Each number is the mean of 60 frames (20 for moved atoms) submitted
back to back with one read back at the end.

| Frame | 27,000 atoms, 52,200 bonds | | 216,000 atoms, 424,800 bonds | |
| --- | --- | --- | --- | --- |
| | WebGPU | OpenGL | WebGPU | OpenGL |
| Camera moved | 0.7 ms | 0.7 ms | 2.0 ms | 2.7 ms |
| Radius scale changed | 0.8 ms | 119 ms | 2.2 ms | 946 ms |
| Bond radius changed | 0.9 ms | 123 ms | 2.4 ms | 953 ms |
| Atoms moved | 2.1 ms | 124 ms | 17 ms | 966 ms |
| First frame | 0.8 s | 0.26 s | 0.9 s | 1.9 s |

The first WebGPU frame includes about 0.4 s in which the Slang compiler starts,
once per process. Molecules that share the program share its compilation.

## Changes to `vtkOpenGLMoleculeMapper`

`vtkOpenGLMoleculeMapper` now tags its object factory override with
`RenderingBackend=OpenGL`, so an application that links both
`VTK::DomainsChemistryOpenGL2` and `VTK::DomainsChemistryWebGPU` gets the
molecule mapper of the backend it prefers.

## Porting

Nothing is deprecated. These points apply when `vtkWebGPUMoleculeMapper` is the
class behind `vtkMoleculeMapper::New()`:

| What | With the WebGPU mapper | What to do |
| --- | --- | --- |
| `GetClassName()` | Returns `vtkWebGPUMoleculeMapper`. | Use `IsA()` or `SafeDownCast()`. |
| A scaled actor | The scale applies to the radii as it does to the positions. `vtkOpenGLMoleculeMapper` keeps the radii of the atoms in world units whatever the scale, and at a scale of 2 its bonds are not drawn. The scale is taken as uniform: atoms stay spheres. | To keep radii that ignore the scale, divide `AtomicRadiusScaleFactor` and `BondRadius` by it. |
| `SetAtomColor()` in the `SingleColor` mode | The atoms have that color. `vtkOpenGLMoleculeMapper` draws them white. | Nothing. |
| Positions | Single precision on the device, as `vtkMolecule` stores them by default. Double precision points are converted. | Nothing. |
| A selection over the lattice | The lattice is left out of a hardware selection. Its points and cells were returned by `GetSelectedAtomsAndBonds()` as atoms and bonds. | Nothing. |

In a build with Slang the mapper draws the glyphs of `vtkMoleculeMapper`
instead, and warns, when the Slang program does not compile, when a texture or
buffer that the Slang types of the shader property declare is not set, or when
the device rejects a pipeline. A molecule is not drawn, and the mapper reports
an error, when the atoms and bonds that are to be drawn do not fit in the
buffers of the device.

The tests of `VTK::DomainsChemistry` that render now name their backend and are
registered as `VTK::DomainsChemistryCxx-OpenGL-*` and
`VTK::DomainsChemistryCxx-WebGPU-*`.
