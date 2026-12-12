# Customizable Slang shaders for WebGPU mappers

`vtkWebGPUPolyDataMapper` can render with Slang shaders (both stages, for
points, lines, and triangles, in
`Rendering/WebGPU/slang/vtkPolyDataSurfaceSlang.slang`). By default they
render exactly like the WGSL template. Every other WebGPU mapper follows the
same request on its prop's shader property:

| Mapper | Slang program | Customization |
|---|---|---|
| Composite (batched) polydata, `vtkWebGPUGlyph3DMapper`, `vtkWebGPUImageSliceMapper` | `vtkPolyDataSurfaceSlang.slang` | All interfaces below |
| Batched labeled data mapper | `vtkLabelsSlang.slang` | All but `ILightingModel` |
| `vtkWebGPUPolyDataMapper2D`, `vtkWebGPUImageMapper` | `vtkPolyData2DSlang.slang` | All but `ILightingModel` |
| `vtkWebGPUComputePointCloudMapper` | `vtkPointCloudSlang.slang` (compute) | All but `ILightingModel` |

A specialization of an interface that a program does not take warns and is
ignored, and a module that fails to compile reports an error while the mapper
renders its program's default types. The point cloud program takes plain
data parameters only, not textures.

With `vtkWebGPUGlyph3DMapper`, `FragmentContext::cellId` is the id the glyph
is selected by, not a cell of the glyph's source, as in the WGSL shaders.

`vtkWebGPUComputePass::SetShaderSource()` now rebuilds the shader of a pass
that has already run. Before, the pass kept the shader it first compiled.

Unlike the WGSL template, the Slang shaders can be customized at runtime
through `vtkWebGPUShaderProperty` with Slang types that implement SlangKit
interfaces. The types are type-checked by the Slang compiler, and can live in
`.slang` files (`LoadSlangModule`) where Slang's language server gives
completion and diagnostics.

- **Typed hooks** (`IShaderHooks`, module `slangkit_hooks`): one method per
  insertion point, each a no-op unless overridden. They replace OpenGL's
  string substitution: `Add*ShaderReplacement` and `Set*ShaderCode` are not
  supported on WebGPU and warn.
- **Higher-level interfaces** (module `slangkit_shading`, shared with
  anari-webgpu): `IMaterial`, `ILightingModel`, `INormalModifier`,
  `ISurfaceOutput` (discard, final color, depth) and `IVertexModifier`.

Actors with PBR interpolation keep their WGSL shaders: the Slang programs do not
implement physically based shading yet.

```cpp
prop->SetSlangModule(R"(
  module my_hooks;
  import slangkit_hooks;
  public struct Stripes : IShaderHooks {
    float3 tint;
    public override void color(inout FragmentContext f) {
      if (frac(f.positionVC.y * 4.f) > 0.5f)
        f.diffuseColor = tint;
    }
  };)");
prop->SetSlangSpecialization("IShaderHooks", "Stripes");
prop->GetFragmentCustomUniforms()->SetUniform3f("hooks.tint", rgb);
```

Fields of the selected types are parameters, set as custom uniforms named by
path (`hooks.tint`, `material.tint`, `vertex.amplitude`). Each field has one
value for both stages, so a field set both as a fragment and as a vertex custom
uniform takes the fragment value, with a warning. Texture fields are
the textures of the same path set with
`vtkWebGPUShaderProperty::SetSlangTexture`, which every prop has; actors also
find `vtkProperty` textures, as with OpenGL. A property texture named by such
a path is bound to its field only: it is not the actor's color texture, and
it can be 1D or 3D.

## The backend's own passes

With the global switch (`vtkWebGPUShaderProperty::SetGlobalUseSlang` or
`VTK_WEBGPU_SLANG=1`), the passes outside the mappers compile from Slang
programs in `Rendering/WebGPU/slang/` as well: the renderer background (solid
and gradient), the deep framebuffer resolve, presenting the window, depth
readback, cell to primitive conversion, the frustum and occlusion cullers, and
`vtkWebGPUContextDevice2D` (2D context drawing). A skybox and the point cloud
mapper's depth copies follow their prop's request instead. These passes take
no customization, render exactly like their WGSL, and fall back to it with one
error when the Slang compile fails.

`vtkWebGPUComputePass::SetSlangShaderSource` takes a Slang compute shader
beside the WGSL one. The pass compiles it through SlangKit with its entry
point, and uses the WGSL source if the compile fails. Bindings are declared
with `[vk::binding(binding, group)]` to match the buffers and textures added
to the pass:

```cpp
pass->SetSlangShaderSource(R"(
  [vk::binding(0, 0)] StructuredBuffer<float> input;
  [vk::binding(1, 0)] RWStructuredBuffer<float> output;
  [shader("compute")] [numthreads(32, 1, 1)]
  void computeMain(uint3 id : SV_DispatchThreadID) { output[id.x] = 2.f * input[id.x]; })");
pass->SetShaderEntryPoint("computeMain");
```

## OpenGL tags and their typed counterparts

| OpenGL tag | `IShaderHooks` method (context) | Higher-level interface |
|---|---|---|
| `CustomBegin`, `Normal`, `TCoord`, `Color` (VS) | `vertex()` (`VertexContext`: model-space position, normal, uv, color) | `IVertexModifier` |
| `PositionVC`, `CustomEnd` (VS) | `position()` (clip-space position) | — |
| `Clip` (FS) | `clip()`: false discards | `ISurfaceOutput::keep` |
| `Color`, `TCoord`, `TMap` (FS) | `color()` (`FragmentContext`: ambient, diffuse, specular colors, opacity, uv) | `IMaterial` |
| `Normal`, `Edges` (FS) | `normal()` (normal, after VTK's normal and tube edges) | `INormalModifier` |
| `Light` (FS), the shader code of `vtkShadowMapPass` | `shadow()` (`ShadowContext`: the visibility of each light, from the shadow maps of the renderer) | — |
| `Light`, `PBR`, `DepthPeeling::PreColor` (FS) | `lit()` (the lit color, after surface edges) | `ILightingModel`, `ISurfaceOutput::finish` |
| `Depth`, `Coincident`, `Picking`, `PrimID` (FS) | `output()` (color, depth, picking ids) | `ISurfaceOutput::depth` |
| `CustomUniforms::Dec` | fields of the hook type | fields of the type |
| `Camera::Dec`, `PositionVC::Dec` | context fields (`modelToClip`, `positionVC`, `fragCoord`) | `SurfaceSample::camera` |
| `System`, `Output`, `UniformFlow`, `ValuePass`, GLES30 tags | — (not needed with Slang) | — |
| Geometry and tessellation tags and code | — (WebGPU has no such stages) | — |

## Tools

- `vtkWebGPUActor::GetSlangParameterSchema()` returns the parameters of the
  selected types as JSON: each field's type, shape, and `[Range]`/`[Label]`
  attributes, and each texture and sampler. A UI can build its controls from
  it once the actor has been rendered with Slang shading; the mapper fills it
  in when it prepares the shaders, so it is empty before the first render.
- With `SLANGKIT_DUMP_DIR` set, every Slang compile writes a reproducer
  bundle (program, modules, defines, specializations, diagnostics, WGSL) to
  a directory named after the pipeline. SlangKit's `skc --replay
  <bundle> -m my_hooks.slang` recompiles it outside VTK with an edited
  module. When a `tint` executable is available, `skc` also validates
  the WGSL, which catches errors that Slang accepts, such as sampling a
  texture in non-uniform control flow.
- Compiled Slang shaders are cached in memory for the process. With
  `VTK_SLANG_CACHE_DIR` set to a directory, they are also cached there on
  disk, keyed on everything the compile depends on (program, modules,
  defines, selected types) and the Slang version, so later runs skip
  compiling the same shaders. Shader properties with search paths
  (`AddSlangSearchPath`) are not cached, because the key cannot cover the
  imported files. VTK reads the variable once per process.

`vtkWebGPURenderPipelineCache::GetPipelineKey()`, `CreateRenderPipeline()` and
`CreateRenderPipelineAsync()` take an optional layout key, for bind group
entries that the shader sources do not determine, such as an actor's Slang
parameters and textures.
