## Customizable volume shading for the WebGPU ray caster

The Slang version of `vtkWebGPUVolumeRayCastMapper`'s ray caster can be customized at runtime, the
way the WebGPU polydata mappers are. A volume's `vtkWebGPUShaderProperty` selects a Slang type
that implements SlangKit's `IVolumeShaderHooks` (module `slangkit_volume`), and the ray caster
calls it on the samples it takes. Each method does nothing unless it is overridden:

| Method      | Runs                                                              | Changes        |
|-------------|-------------------------------------------------------------------|----------------|
| `clip()`    | Before a sample is read, in every blend mode; `false` skips it     |                |
| `opacity()` | After the opacity transfer function, before the step correction   | `opacity`      |
| `color()`   | After the color transfer function, on samples that are not clear  | `color`        |
| `lit()`     | After lighting                                                    | `color`        |
| `output()`  | Once per ray that the volumes cover                               | the ray's color |

`opacity()`, `color()` and `lit()` run where samples are classified: in the composite blend mode,
on isosurfaces and on slices. The intensity projections and the additive and average blend modes
call `clip()` and `output()` only.

The first four take a `VolumeSample`: the index of the volume in the pass, the texture and world
coordinates of the sample, its distance along the ray and the step, the values read, the
normalized scalar, the gradient when the march computed one, and the color and opacity so far.

```cpp
auto* shader = vtkWebGPUShaderProperty::SafeDownCast(volume->GetShaderProperty());
shader->SetSlangModule(R"(
  module my_volume_hooks;
  import slangkit_volume;
  public struct CutAway : IVolumeShaderHooks {
    float  cut;
    float3 tint;
    public override bool clip(VolumeSample s) { return s.position.x < cut; }
    public override void color(inout VolumeSample s) { s.color *= tint; }
  };)");
shader->SetSlangSpecialization("IVolumeShaderHooks", "CutAway");
shader->GetFragmentCustomUniforms()->SetUniformf("hooks.cut", 0.f);
shader->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", rgb);
```

Fields of the type are set as fragment custom uniforms named `hooks.<field>`, and texture fields
with `SetSlangTexture("hooks.<field>", texture)`, as for the polydata mappers. Selecting a module
or a type turns the Slang ray caster on for the pass.

One program draws every volume of a pass, so the types of the first volume that selects one for
`IVolumeShaderHooks`, with that volume's values for their fields, are used for all of them. The mapper warns when two volumes
select different types. A hook tells the volumes apart by `VolumeSample::volume`.

A module or type that does not compile reports an error and the volumes are drawn with the default
types. So does a module that Slang compiles into WGSL that WebGPU does not take, such as one that
calls `Sample()` on a texture: a hook runs inside the loop of the march, where WGSL only allows
`SampleLevel()`. A texture field without a texture warns and the pass uses its WGSL shaders. The ray caster
takes `IVolumeShaderHooks` only: a type selected for another interface warns and is ignored.
Empty space skipping leaves out the cells that the transfer functions empty before any hook runs,
so `opacity()` cannot make those visible. An isosurface is found between two samples that `clip()`
both keeps. A `vtkMultiVolume` selects the types with its own shader property, not with those of
the volumes on its ports. A maximum or minimum intensity projection with a
selected type visits every cell, since `clip()` may hide the samples that its skipping counts
on.

This needs a SlangKit whose `kVolumeInterfaceVersion` is 3 and whose
`kVolumeInterfaceRevision` is 1 or more. With another one the Slang ray caster reports that and
the pass uses its WGSL shaders.
