# VTK::DomainsChemistryWebGPU

Molecule rendering for the WebGPU backend. One class:

- `vtkWebGPUMoleculeMapper`, an object factory override of `vtkMoleculeMapper`
  tagged with `RenderingBackend=WebGPU`. It draws atoms and bonds as spheres and
  cylinders that a fragment shader intersects with the view ray, instead of
  building glyph geometry on the CPU.

Code that creates a `vtkMoleculeMapper` does not change. An application gets the
WebGPU class by linking this module and rendering with the WebGPU backend:

```cmake
find_package(VTK REQUIRED COMPONENTS
  DomainsChemistry
  DomainsChemistryWebGPU
  RenderingWebGPU)
```

## How a frame is drawn

`vtkMoleculeMapper` turns a molecule into two glyph data sets, one point per
atom and one per bond cylinder, and hands them to two `vtkGlyph3DMapper`s.
Every change to the molecule or to a setting such as the radius scale builds
those data sets again. The WebGPU mapper keeps the molecule itself on the
device and leaves the rest to the shaders.

1. Four storage buffers hold the molecule: the positions of the atoms as the
   molecule stores them, a radius and a color per atom, the two atoms and the
   bond of each cylinder, and a color per bond when bonds have their own.
2. The atoms are one instanced draw call of four vertices and the bonds are
   another of six. There are no vertex buffers. The vertex shader reads the
   atom or the bond of its instance and places a proxy around it: a square
   around the outline of a sphere, or the side and the end of a cylinder's
   bounding box that face the eye.
3. The fragment shader casts the ray of its pixel against the sphere or the
   cylinder with SlangKit's `intersectSphere` and `intersectCappedCone`,
   discards the pixels that miss, and writes the depth of the point it hits.
   Atoms and bonds are therefore exact at every zoom, intersect each other and
   the rest of the scene per pixel, and cost two triangles per atom and four
   per bond.
4. The point is shaded by SlangKit's surface shading, the program that shades
   polygons, with the lights and the material of the actor.

With a perspective camera the outline of a sphere is the circle where the cone
from the eye touches it, which is nearer and smaller than the sphere's great
circle. The proxy is a square in the plane of that circle, so it covers the
sphere however wide the view angle is. When the eye is inside an atom or a
bond, the proxy covers the viewport and the ray shows the inside.

The proxies are placed across the rays of the view, which the vertex shader
takes from the projection matrix. A view shear (`vtkCamera::SetViewShear`)
turns the rays of a parallel camera away from its axis and moves the eye of a
perspective camera off it, and atoms and bonds are drawn whole in both.

## What a change costs

The radius scale, the bond radius, the atom and bond colors of the
`SingleColor` modes, and the material and the transform of the actor live in
one uniform block of 240 bytes. Changing any of them writes that block, per
renderer and actor, and only when its bytes differ from the ones on the
device. The camera is not in the block. The shaders take the view and the
projection from the bind group of the renderer, so a frame in which only the
camera moved writes nothing for the molecule.

A molecule changes its arrays in place and reports it with its own modification
time, so the mapper cannot tell from the time alone what changed. When the time
moves, the mapper lists the positions, the atoms, the cylinders and the bond
colors again and compares each list to the one on the device. Only the lists
that differ are uploaded. A step of a trajectory, where atoms move and nothing
else changes, uploads the positions and leaves the other three buffers alone.
A change of a bond order uploads the cylinders alone.

The array and the lookup table that give the bonds their own colors are often
changed in place too. `GetMTime()` of the mapper includes their times, so the
actor asks again whether the molecule is translucent when they change.

Colors come from the lookup table of the mapper. The table of
`vtkPeriodicTable` looks colors up by annotation, which compares a `vtkVariant`
for every value. The mapper asks the table once per atomic number and not once
per atom.

## Bonds

A bond colored by its atoms is one cylinder that changes color half way, where
the glyph path draws two half cylinders. A double or a triple bond is two or
three cylinders side by side, as in `vtkMoleculeMapper`.

The part of a bond inside an opaque atom is never seen. Fragments write their
own depth, which rules out the early depth test that would have discarded them,
so the vertex shader shortens each cylinder to the part outside its two atoms
and drops a bond that is hidden altogether. Bonds are drawn whole when the
molecule is translucent, when atoms are not rendered, and when the shader
property of the actor customizes the Slang program, since a hook may move the
atoms or cut them open.

## Translucency and selection

A translucent molecule goes through the order independent transparency of the
renderer. Each atom and bond is then a shell: the fragment shader also casts
the ray from behind and adds the far side to the A-buffer. A lookup table or
bond colors with opacity below one make the molecule translucent as the opacity
of the actor does.

The opacities are those of the colors in a lookup table. The alpha that a
table applies to all of its colors (`vtkScalarsToColors::SetAlpha`) is not
one of them: the mapper sets it to one while it maps and gives the table its
own back, as `vtkMapper` does. Bond colors of three or four components are
used as they are and do not go through the lookup table of the bonds.

`FrontfaceCulling` and `BackfaceCulling` of the property cull the near and the
far side of each atom and bond, opaque or translucent. With the near sides
culled an opaque molecule shows its insides. Where the near plane cuts an atom
open, what shows is its far side.

The fragments that color a frame also write the ids a `vtkHardwareSelector`
reads: the id of an atom, or the number of atoms plus the id of a bond, which
`GetSelectedAtomsAndBonds()` separates. Ghost atoms are not drawn. Their bonds
are. The lattice is left out of a selection: its points and cells have ids of
their own, which would be taken for atoms and bonds.

## Shadows

With `vtkRenderer::SetUseShadows(true)`, or the shadow map render passes, atoms
and bonds cast shadows and receive them as the surfaces of the renderer do.

The renderer draws the props of mappers such as this one into the shadow map
of each light with the pipelines of the frame, and a bind group that has the
view and the projection of the light. Since the shaders place the proxies and
cast the rays with what that bind group holds, each atom and bond is ray cast
again from the light, and the map has the depth of exact spheres and cylinders.

A lit fragment looks the maps up as a fragment of a surface does, through
`ISurfaceSource::shadow()`, so the `shadow()` hook of a shader property sees
the shadow that falls on an atom. The lookups are compiled into a variant of
the program that an actor only uses while its renderer draws shadows and it
receives them. `vtkProp::SHADOW_OCCLUDER()` and `vtkProp::SHADOW_RECEIVER()`
apply to the actor of a molecule as to any other.

Two limits:

- A translucent molecule casts no shadow. The renderer draws translucent
  shadows for the polydata mappers alone. It receives shadows.
- With a SlangKit library that has no `shadow()` hook, a molecule casts shadows
  and receives none, and the mapper says so in a warning.

## Customizing the shader

The Slang types that a `vtkWebGPUShaderProperty` selects apply to a molecule as
they do to a surface: the material, the lighting model, the surface output, the
vertex modifier and the shader hooks. The vertex modifier and the vertex hook
see each atom as a point of the molecule, with the id of the atom as its point
id, and the bonds follow the atoms they move:

```cpp
auto* shader = vtkWebGPUShaderProperty::SafeDownCast(actor->GetShaderProperty());
shader->SetSlangModule(R"(
module wobble;
import slangkit_shading;
public struct Wobble : IVertexModifier {
  float time;
  public VertexSample modify(VertexSample v) {
    v.position += 0.3f * sin(time + float3(1.f, 2.f, 3.f) * float(v.pointId));
    return v;
  }
};
)");
shader->SetSlangSpecialization("IVertexModifier", "Wobble");
shader->GetVertexCustomUniforms()->SetUniformf("vertex.time", time);
```

The position hook, which moves a vertex of a surface after it is projected,
moves the center of an atom. The atom is drawn around the point of the view
that projects to where the hook leaves the center, with the radius it has
there, so a hook that shifts the molecule on the screen shifts whole spheres
and cylinders and not the corners of their proxies.

A ray hits an atom or a bond twice, and the clip hook and the surface output
are asked about each hit. Where they turn the near side down, the far side
shows, as the back faces of a polygonal sphere show where its front faces are
clipped. An opaque molecule shades both hits of every pixel for this, which it
does only when the shader property customizes the program.

## Differences from `vtkOpenGLMoleculeMapper`

Parity with the OpenGL impostors is not the goal where they are wrong or slow.

- The transform of the actor applies to the radii as it does to the positions,
  so a scaled actor draws a scaled molecule. The OpenGL impostors keep the
  radii of the atoms in world units whatever the scale of the actor, and at a
  scale of 2 their bonds are not drawn. Here the scale is taken as uniform, the
  cube root of the determinant: atoms stay spheres.
- `AtomColor` is the color of the atoms in the `SingleColor` mode, whatever
  `MapScalars` says. The OpenGL impostors draw those atoms white.
- A setting of the mapper costs one write of the uniform block, where the
  glyph data sets are built again.

## When the mapper draws glyphs

The impostors are a Slang program, so they need a VTK built with
`VTK_USE_SLANG`, which is off by default. A build without it draws the glyphs
of `vtkMoleculeMapper` with the WebGPU glyph mapper, as it did before this
class, and says nothing about it.

A build with Slang falls back to the same glyphs, and says why in a warning,
when:

- the Slang program does not compile;
- a texture or a buffer that the Slang types of the shader property declare is
  not set;
- the device rejects a pipeline.

The choice is made per actor and renderer, so one mapper can draw impostors for
one actor and glyphs for another. A reason is reported once, not once per frame
or per actor. `GetImpostorsActive()` says which path the last render took. In a
renderer that is not a `vtkWebGPURenderer` the class behaves as
`vtkMoleculeMapper`.

A molecule is not drawn at all, and the mapper reports an error, when what is
to be drawn of it does not fit in the buffers of the device
(`maxStorageBufferBindingSize`). The impostors take 12 bytes per atom and 16
per bond cylinder, and bonds that are turned off take none. The glyphs are no
way out of that limit: they take a 64 byte transform per atom and per
cylinder. The same check is made before the mapper draws glyphs for any other
reason, since the glyph mappers do not stop at a buffer that the device turns
down.

The lattice is drawn as lines by the mapper of the superclass in both cases,
and a mapper without a molecule draws nothing in both.

## Known costs

`vtkMolecule` has no time of its own for its bonds, so the cylinders are listed
again whenever the molecule changes, which was measured at about 7 ms for
425,000 bonds. The list is uploaded only when it differs.
