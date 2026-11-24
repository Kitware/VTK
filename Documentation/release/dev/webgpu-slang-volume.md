## WebGPU volumes ray cast from Slang

`vtkWebGPUVolumeRayCastMapper` can draw with a Slang version of its ray caster. Turn it on with
the global Slang switch (`vtkWebGPUShaderProperty::SetGlobalUseSlang`, or `VTK_WEBGPU_SLANG=1`)
or with `UseSlang` on a volume's shader property. It renders like the WGSL ray caster in every
blend mode and feature the mapper supports, and falls back to it with one error if the Slang
compile fails. It is built on SlangKit's `slangkit_volume` module: a single volume pass is marched
by the module's shared ray march, with empty space skipping and intensity projection pruning, and
the cell classification compute pass uses the module's classification too. Customizing volume
shading through Slang interfaces is not available yet.
