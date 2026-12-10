# WebGPU Slang: storage buffers, Python mappers and surface LIC

Slang customizations of `vtkWebGPUPolyDataMapper` can now read arbitrary data and be
set up by a mapper from its input, so a shader can evaluate a field per pixel instead of
interpolating colors between points.

- **Storage buffers from data arrays.** `vtkWebGPUShaderProperty::SetSlangBuffer("hooks.values", array)`
  binds a `vtkDataArray` (32-bit types) to a `StructuredBuffer` parameter of the
  customization, as `SetSlangTexture` binds a texture. The buffer is uploaded again when
  the array is modified.
- **Computed buffers.** `SetSlangComputedBuffer` names a storage buffer that a compute
  entry point of the property's Slang module fills from the property's other buffers.
  It runs again only when one of its inputs, its specification or the module changes.
  The entry point imports `vtk_compute`, whose `vtkComputeThreadIndex(id)` and
  `vtkComputeThreadCount()` give a thread's number and the threads asked for. A
  property's buffers are uploaded once per change and shared by every pipeline that
  draws with it.
- **Instanced polygons.** `vtkWebGPUPolyDataMapper::SetNumberOfInstances` draws the
  polygons' triangles that many times, with the instance in the hooks' vertex and
  fragment contexts, so the input can be a template whose points a vertex hook places.
  `SetDrawnBounds` gives the bounds of what is drawn in that case.
- **Mappers that set up their own customization.** A `vtkWebGPUPolyDataMapper` can own a
  Slang shader property (`SetSlangShaderProperty`), used instead of the actor's, and
  sets it up in the virtual `PrepareSlang`, called each frame before the Slang resources
  are bound, or in an observer of the `UpdateShaderEvent` it fires
  (`GetCurrentRenderer()` and `GetCurrentActor()` say for what).
  `vtkmodules.util.vtkMapper.VTKPythonMapperBase` is such a mapper in Python: subclass it
  and override `RequestSlang(renderer, actor)`. Its C++ object is a plain
  `vtkWebGPUPolyDataMapper`.
- **Interactive fragment uniforms.** `GetInteractiveFragmentCustomUniforms()` replace the
  fragment custom uniforms of the same names while the render window's desired update
  rate is at least `InteractiveUpdateRate`, as during an interaction: a cheaper setting
  (fewer iterations, say) switched by the renderer's own interactor.
- **Surface LIC.** `vtkWebGPUSurfaceLIC`, set on a `vtkWebGPURenderer` with
  `SetSurfaceLIC`, runs image-space line integral convolution after each render on what
  the Slang hooks wrote into the ids target (a field's screen direction, its magnitude,
  the view depth and a surface-fixed noise), within the renderer's viewport, and
  composites it over the surface's color.
  Hooks' fragment contexts gain `positionMC`, `modelToClip` and `viewport` for this.

These need a SlangKit that plans read-only storage buffers as resources and gives hooks
the draw's instance and the fragment's model position.

Serialization sends a shader property's Slang module and settings, not yet its buffers,
computed buffers or interactive uniforms (as for its specializations and custom
uniforms), so a client draws a customization that reads buffers without it. The surface
LIC's parameters are serialized.

Fixes in the WebGPU renderer:

- A mapper given new data with `SetInputData` drew its old input, freed once nothing else
  held it, when no culler asked for its bounds every frame.
- A renderer on a layer above another (an overlay with orientation axes or annotations)
  replaced the selection ids below it with its background's, so hardware selection found
  nothing under it.
- Translucent geometry in front of a surface with a surface LIC no longer replaces what
  the opaque surface's hooks wrote for the LIC.
