# Shadows in the WebGPU backend

The WebGPU backend now draws shadows when `vtkRenderer::SetUseShadows(true)` is set, for actors
with flat, Gouraud, Phong and physically based shading.

Each light that casts shadows gets a shadow map: the depth of the props that cast shadows, seen
from the light, in a view fitted to the bounds of those props. The maps do not depend on the
camera, so they are only drawn again when a light or a prop is modified. A fragment compares its
depth with the map through a 5x5 percentage closer filter, which gives shadows that are dark up to
where a prop touches the surface it shadows, on the prop itself too, with an edge a few texels
wide. `vtkLight::SetShadowAttenuation()` tells how much of the light a shadow removes.

- Directional lights and spot lights with a cone angle below 90 degrees cast shadows. A headlight
  does not, unless `vtkLight::CAST_SHADOWS()` asks for it. A positional light that shines all
  around never does.
- `vtkProp::SHADOW_OCCLUDER()` and `vtkProp::SHADOW_RECEIVER()` tell whether a prop casts and
  receives shadows. By default, a prop with opaque geometry casts shadows, and a lit prop receives
  them. Translucent props cast no shadows, nor does a composite prop with a translucent block.
- `vtkWebGPURenderer::SetShadowMapResolution()` sets the size of the maps, 1024 texels by default.
  A map covers every prop that casts shadows, so a larger scene needs larger maps for shadows that
  are as sharp.
- Image based lighting is not shadowed.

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

The hook needs a SlangKit library that has it. With an older one, a prop that receives shadows is
drawn by the WGSL shaders, with a warning.
