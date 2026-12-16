# Shadows in the WebGPU backend

The WebGPU backend now draws shadows when `vtkRenderer::SetUseShadows(true)` is set, for actors
with flat, Gouraud, Phong and physically based shading.

Each light that casts shadows gets a shadow map: the depth of the props that cast shadows, seen
from the light, in a view fitted to the bounds of those props. The maps do not depend on the
camera, so they are only drawn again when a light moves or a prop is modified. A fragment compares
its depth with the map through a 5x5 percentage closer filter, which gives shadows that are dark up
to where a prop touches the surface it shadows, on the prop itself too, with an edge a few texels
wide. `vtkLight::SetShadowAttenuation()` tells how much of the light a shadow removes.

- Directional lights and spot lights with a cone angle below 90 degrees cast shadows. A headlight
  does not, unless `vtkLight::CAST_SHADOWS()` asks for it. A positional light that shines all
  around never does. The shadows of a camera light follow `vtkRenderer::SetUserLightTransform()`,
  as its light does. Only the first 64 lights of a renderer cast shadows. When a headlight is the
  only light, physically based actors take no shadow from it: they are lit from the position of
  the camera, as in the OpenGL backend, not along the view direction of its shadow map.
- `vtkProp::SHADOW_OCCLUDER()` and `vtkProp::SHADOW_RECEIVER()` tell whether a prop casts and
  receives shadows. By default, a prop with opaque geometry casts shadows, and a lit prop receives
  them; an unlit prop never does. An assembly gives its keys to its parts. A key of 0 keeps a prop
  from casting shadows, but a key of 1 cannot make a prop cast that draws nothing it could cast
  with: translucent image actors, volumes, the point clouds of `vtkWebGPUComputePointCloudMapper`,
  and actors without a mapper or without geometry cast no shadows. A `vtkImageSlice` is drawn with
  the opaque geometry unless `ForceTranslucent` is on, so it casts a full shadow even when its
  property's opacity is below 1.
- Translucent actors cast partial, colored shadows. A translucent surface lets 1 - opacity of the
  light through, tinted by its color in proportion to its opacity: a red surface of opacity 0.5
  lets 0.5 × (1, 0.5, 0.5) of the light through, and the light that crosses both faces of a closed
  surface is filtered twice. The surfaces in front of the nearest translucent one, from the light,
  are not tinted, the translucent one included, but a surface between two translucent ones gets
  the light that both let through. An actor with translucent and opaque blocks casts both
  shadows, with and without the deep framebuffer. Translucent actors of other mappers than the
  polydata, composite and glyph mappers, subclasses of them included, cast no shadows, and
  neither do actors of opacity 0, unless a block opacity, a back face property or shader code of
  their own can give them one. Modify a composite dataset after modifying one of its blocks in
  place: whether a block is opaque or translucent, for its shadow as for the frame, is computed
  again when the composite dataset is modified.
- The maps of the opaque props only hold depth. The polydata mappers, which also draw composite
  datasets, glyphs and images, draw them with pipelines that write depth alone: no colors, lights
  or ids, and no fragment shader at all for a mesh without clipping planes or texture. The texels
  of opacity 0 of the texture of an actor cut holes in its shadow, as in the OpenGL backend. A
  Slang program still runs whole, as its hooks can discard fragments. The props of other mappers,
  and of subclasses of these mappers, which can add shader code of their own, are drawn into the
  maps afterwards with the pipelines of the frame. Translucent actors add two more maps for each
  light: the depth of the nearest one, and the light that they let through.
- `vtkWebGPURenderer::SetShadowMapResolution()` sets the size of the maps, 1024 texels by default,
  up to the largest texture of the device. A map covers every prop that casts shadows, so a larger
  scene needs larger maps for shadows that are as sharp. The maps are released when shadows are
  turned off.
- Image based lighting is not shadowed.

These cases are not supported yet:

- A model transform of the camera, `vtkCamera::SetModelTransformMatrix()`, that scales. The offset
  that keeps a surface from shadowing itself is sized in the units of the scene, so a transform
  that shrinks the scene a lot can make shadows disappear. A spot light seen through a transform
  that scales one axis much more than the others can also light places that its shadow map does
  not cover, which are then unshadowed.
- Geometry that a compute pipeline moves out of the bounds of its prop. The maps cover the bounds
  that the props report, so the geometry casts no shadow where it leaves them. A prop that casts
  shadows and covers the motion, such as the surface it moves over, which casts shadows by
  default, keeps it in the maps.

`vtkShadowMapPass` and `vtkShadowMapBakerPass` draw the same shadows in a chain of render passes,
see `shadow-map-passes-core.md`.

The shadows differ from those of the OpenGL backend, whose `vtkShadowMapPass` filters exponential
shadow maps: those let light through where a prop is close to the surface it shadows.

The Slang programs draw the same shadows, and a user's module can change them with the new
`shadow()` hook of `IShaderHooks`, which runs once per light on a `ShadowContext`: the fragment,
the light, whether the light has a shadow map there, and `visibility`, the fraction of the light
that reaches the fragment.

```slang
module my_hooks;
import slangkit_hooks;
public struct SoftShadows : IShaderHooks {
  float floor;
  public override void shadow(inout ShadowContext s) {
    if (s.mapped)
      s.visibility = max(s.visibility, floor);
  }
};
```

`visibility` is what the opaque props leave of the light. The tint of the translucent props is
applied to the light before the hook sees it, and a Slang program that casts a translucent shadow
tints it with the diffuse color of its fragments and their opacity once its hooks have run.

The hook needs a SlangKit library that has it. With an older one, a prop that receives shadows is
drawn by the WGSL shaders, with a warning, for its lit primitives only: a prop that receives no
shadows, and primitives that are not lit, such as thin lines, keep their Slang shading.

A renderer that draws no shadows binds no more resources than before: the shadow maps and their
parameters are only bound while shadows are drawn. The maps are drawn again when the Slang shaders,
the custom uniforms, the Slang textures or the information keys of a prop that casts shadows
change, as they can clip or move it. While a compute pass of the renderer can write the buffers of a
prop that casts shadows, through a compute render buffer of its polydata mapper, the maps are drawn
in every frame: from the frame its pipeline is added in, until the pipeline releases its passes,
and in one more frame after a pass that runs after the renderer draws. The parts of an assembly
that cast shadows, other than actors and image slices, such as a `vtkAxesActor`, draw the maps
again in every frame, as the assembly modifies them whenever it places them.
