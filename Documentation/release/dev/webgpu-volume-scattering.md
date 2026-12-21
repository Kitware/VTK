## Volumetric scattering in the WebGPU volume mapper

`vtkWebGPUVolumeRayCastMapper` now implements the volumetric shading model of
`vtkGPUVolumeRayCastMapper`. The existing properties control it, so an application that already
uses them with the OpenGL mapper needs no changes:

```cpp
mapper->SetVolumetricScatteringBlending(2.0); // 0: gradient shading only, 2: volumetric only
mapper->SetGlobalIlluminationReach(1.0);      // how far back along a light ray shadows come from
volume->GetProperty()->SetScatteringAnisotropy(0.3);
volume->GetProperty()->ShadeOn();
```

The OpenGL mapper casts a shadow ray towards every light from every sample, which is why it turns
the model off during interaction. The WebGPU mapper follows each light through the volumes once,
in a compute pass, into a light-space 3D texture that the ray march then reads with a filtered
lookup. Only the last one and a half texels of the way to a sample are marched per sample, to
keep surfaces from shadowing themselves in bands. The texture is rebuilt only when the lights,
the volumes or their transfer functions, clipping, cropping or masks change, so orbiting a scene
that has its own lights does not rebuild it.

The default headlight with a `GlobalIlluminationReach` of 1 needs no texture at all: its light
travels the path the view ray does, so the transmittance the ray has already accumulated is the
answer. A headlight with a shorter reach uses the texture and rebuilds it when the camera moves.

For a shaded 512x512x256 16-bit volume at 1000x800 on an RTX A5000 with an orbiting camera,
scattering with a reach of 1 costs 3.7 ms per frame under the headlight (OpenGL: 114 ms), 5.5 ms
with one directional light (OpenGL: 126 ms) and 7.1 ms with two (OpenGL: 277 ms). Without
scattering both mappers take about 3.7 ms.

Compared with the OpenGL mapper:

- Scattering stays on during interaction.
- Every composited volume in the renderer casts shadows, including onto other volumes. The OpenGL
  mapper casts them from its first input only.
- The light reaching a sample is summed over four octaves of decreasing extinction, strength and
  anisotropy, an approximation of multiple scattering. Shadowed regions are lifted rather than
  going black, and self-shadowed surfaces are brighter than in OpenGL. With one octave the two
  mappers agree to within a couple of grey levels for directional lights and the headlight.
- Shadow edges are as sharp as the light texture, which has one texel per voxel along the
  diagonal of the volumes up to a 64 MB budget (203 texels a side). Shadows of large volumes, and
  shadows cast far from a point light close to the volume, are softer than in OpenGL.
- A positional light with a cone angle of more than 90 degrees is treated as a point light, as
  the surface model treats it. The OpenGL volumetric model applies the spot exponent to it.
- `VolumetricScatteringBlending` and `GlobalIlluminationReach` are read from each mapper in the
  renderer. A volume whose mapper leaves the blending at 0 still casts shadows on the others.
  The light texture is built for the largest reach, so a mapper with a shorter reach that still
  extends past the near march gets the largest one.

The Slang version of the ray caster implements the same model, and the `IVolumeShaderHooks` type
a volume's `vtkWebGPUShaderProperty` selects shapes the shadows too: `clip()` and `opacity()` are
called on every sample a light passes through, so samples they reject or make transparent cast no
shadow, and `lit()` runs after the volumetric model. `scatter()` is called for each light and
each octave a sample is lit by, with the value of SlangKit's Henyey-Greenstein phase function and
the fraction of the light that reaches the sample, so a type can replace the phase function or
deepen or lift the shadows. This needs a SlangKit whose `kVolumeInterfaceVersion` is 3 and whose
`kVolumeInterfaceRevision` is 1 or more.
With a selected type the light texture is
rebuilt every frame, since a hook may depend on the camera or on its own uniforms. The light pass
is compiled as a separate program, so a hook that is only valid in a fragment stage, for example
one that uses `discard`, keeps drawing; such a volume is drawn without scattering and the
coordinator reports it once.

`vtkWebGPUVolumeRayCastCoordinator::GetNumberOfLightPasses()` reports how many times the light
texture has been built.
