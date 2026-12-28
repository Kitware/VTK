# WebGPU physically based rendering - Developer guide

This document describes how `vtkWebGPUPolyDataMapper` shades actors whose property uses
`SetInterpolationToPBR()`: where the material and environment data live on the GPU, how the
fragment shader is assembled, and the tools available to debug it. The shading model is the one of
the OpenGL backend, so that both backends render a scene the same way and share test baselines.

## Data flow

| Data | Producer | GPU resource | Bound at |
|------|----------|--------------|----------|
| Material parameters | `vtkWebGPUActor::CacheActorShadeOptions` | actor storage buffer, `ActorColorOptions` | group 1, binding 0 |
| Material textures | `vtkProperty::SetBaseColorTexture` and friends | property textures uploaded by `vtkWebGPUActor` | group 1, after the actor texture |
| Punctual lights | `vtkWebGPURenderer::UpdateLights` | `SceneLights` storage buffer | group 0, binding 1 |
| Image based lighting | `vtkWebGPUEnvironmentMap` | sampler, prefilter and irradiance cubes, BRDF table, parameters, spherical harmonics | group 0, bindings 2 to 7 |

### Material parameters

`ActorColorOptions` in `wgsl/ActorColorOptions.wgsl` mirrors
`vtkWebGPUActorInternals::ActorBlock::ColorOptions`. The C++ structure is checked against the WGSL
layout with `static_assert`s: vec3 members are 16 byte aligned in WGSL, so every vec3 is followed by
a scalar or explicit padding in C++. When adding a field, keep both declarations in the same order
and update the size assertion.

### Material textures

`vtkWebGPUActorInternals::GetPBRTextures()` returns the property textures sampled by the shading,
in a fixed order (base color, ORM, emissive, normal, anisotropy, coat normal). Both the actor bind
group and the WGSL declarations of the mapper are built from it, so they cannot disagree. Textures
with `UseSRGBColorSpaceOn()` use an sRGB format and are decoded by the hardware.

### Image based lighting

`vtkWebGPURenderer::UpdateEnvironmentMap()` uploads the environment texture and calls
`vtkWebGPUEnvironmentMap::Update()`, which regenerates the textures only when the environment
changed. The compute shaders live in `wgsl/IBL*.wgsl`:

- `IBLEnvironmentCube.wgsl` converts the source, a cube map or an equirectangular image, into a
  RGBA16Float cube map and fills its mip chain. Cube map sources are remapped with the environment
  basis (right, up, right x up) like `vtkPBRPrefilterTexture` does.
- `IBLPrefilter.wgsl` prefilters the cube with GGX importance sampling. Level `i` holds roughness
  `i / levels`, and the shading samples it at `roughness * (levels - 1)`, as the OpenGL backend.
- `IBLIrradiance.wgsl` and `IBLSphericalHarmonics.wgsl` compute the diffuse irradiance as a cube map
  and as nine spherical harmonics coefficients premultiplied for a Lambertian lobe.
- `IBLBRDFLookupTable.wgsl` computes the split-sum lookup table.

The environment is looked up in world space with
`environment_rotation * transpose(mat3(scene_transform.view))`, where `environment_rotation` holds
the transpose of `vtkRenderer::GetEnvironmentRotationMatrix()`.

## Shader assembly

The WGSL functions shared by every PBR pipeline are in `wgsl/PBRFunctions.wgsl`. They take two
structures, `PBRSurface` (normal, view vector and tangent frame) and `PBRMaterial` (albedo, metallic,
roughness, Fresnel terms, anisotropy and clear coat). Keeping the BRDF behind these structures is what
allows replacing them with Slang interfaces later without touching the mapper.

`vtkWebGPUPolyDataMapper::ReplaceFragmentShaderLights` builds the body of the fragment shader with
`BuildPBRLightingSource()`. What changes the bindings is specialized at compile time: image based
lighting, tangents and each material texture. What only changes values is a run time branch on the
actor uniforms, because a mapper builds one pipeline shared by all the actors that render it:
clear coat and anisotropy are enabled when their strength is not zero. `GetShadingFeatures()` packs
the compile time choices into a key, and the pipelines are rebuilt when the key of an actor changes.

## Debugging

- `VTK_WEBGPU_PBR_DUMP_DIR=<directory>` writes the generated lookup table, the irradiance and
  prefilter cube faces as PFM images and the spherical harmonics coefficients as text, every time
  the environment textures are regenerated.
- `vtkWebGPURenderer::SetPBRDebugView()` displays one input or term of the shading instead of the
  shaded color: albedo, normal, roughness, metallic, ambient occlusion, emissive, F0, N.V, direct
  lighting, diffuse or specular image based lighting.
- WGSL compilation errors and warnings are logged with the offending line and its neighbors.
- Every compute and render pass of the environment generation has a label, visible in GPU capture
  tools such as RenderDoc or the Xcode frame debugger.

## High dynamic range and image processing passes

`vtkWebGPUToneMappingPass`, `vtkWebGPUHexagonalBokehBlurPass` and `vtkWebGPUSSAOPass` make their
renderer draw into a RGBA16Float texture, and process it once the renderer has recorded its
commands. Because a pipeline is created for one color format, the renderer runs its render passes
without props before it synchronizes the device resources. Each of these passes then adds its
`vtkWebGPUImageProcessingStage` to the renderer. The renderer draws into the texture of the last
stage, and each stage resolves into the texture of the stage added before it, the first one into the
render window, inside the viewport of the renderer. When the occlusion culler records the visible
props of the previous frame first, through `EncodePropListRenderCommand()`, the stages are not
resolved for that recording: the frame recorded afterwards draws into the same texture, and a stage
that blends over the render window must composite it once. The renderer releases the graphics
resources of its props when its color format changes. Pipelines that draw the geometry of a
renderer must take their color format from `vtkWebGPURenderer::GetColorTextureFormat()`, and those
of its overlays from `GetOverlayColorTextureFormat()`: with FXAA, or with `UseSSAO` and no render
pass, the renderer draws the overlays and volumes into the render window once the stages have
resolved, so that neither FXAA nor the occlusion of the geometry behind them applies to them. These
settings can change between frames, so overlay pipelines are rebuilt when that format changes. When
`DrawsOverlaysIntoImageProcessingStage()` is true, overlays must also write their coverage into the
alpha of the stage texture, which a stage may composite by alpha; the context device otherwise
leaves the alpha of the render window alone.

The tone mapping pass applies one of the operators of `vtkToneMappingPass`. The shaders keep writing
gamma encoded colors, which the resolve linearizes before tone mapping, so the same shader serves
both cases.

With `SetSkyboxBlurEnabled(true)`, the renderer gives its skybox its own
`vtkWebGPUHexagonalBokehBlurPass`, as the OpenGL renderer does. It draws the skybox into the texture
of that pass in a render pass of its own, resolves the blur into the color texture of the geometry,
and draws the geometry over it, keeping the color but clearing the depth. That render pass has its
own depth texture, as the OpenGL pass draws the skybox without depth: the depth of the window can
hold the geometry of the layers below, which must not hide the skybox. The skybox rebuilds its
pipeline when the format it draws into changes, as it does when the blur is turned on or off.

`vtkWebGPUSSAOPass` computes ambient occlusion from the depth texture of the render window alone,
read through a depth-only view once the renderer has drawn. Its occlusion stage unprojects each
pixel with the inverse of the camera projection, reconstructs a face normal from the neighbor on
each axis whose depth is closest, and tests the hemisphere kernel of `vtkSSAOPass` against the
depth, with the radius, bias and intensity settings and the range check of the OpenGL shader. It
writes the occlusion into a R8Unorm texture, which its combine stage multiplies with the color,
after the 3x3 blur of the OpenGL implementation when Blur is on, which keeps the background
untouched. With `vtkRenderer::UseSSAO`, as in the OpenGL renderer, only the opaque geometry is
occluded: the renderer resolves the translucent fragments of its deep framebuffer over the render
window after the stage, and draws the volumes and overlays after that. With
`UseDeepFramebufferTransparency` off, translucent geometry is blended into the texture of the stage
and is occluded with the rest. An explicit `vtkSSAOPass` occludes everything its delegate draws. A
renderer that keeps the colors of the window, a layer over others or a renderer with Erase off,
draws into a texture cleared to transparent black, so the combine blends its premultiplied colors
over the render window rather than replacing them. Each resolve writes its parameters into a buffer
of its own, since the queue writes them all before the commands of the frame run, and renderers may
share the pass. The kernel rotates per pixel with interleaved gradient noise rather than the blue
noise texture of the OpenGL render window. The projection is passed as rows applied with dot
products, so that the Slang and WGSL shaders share no matrix convention. Without a render pass of
its own, the renderer adds this stage when `UseSSAO` is on, outside hardware selection, with the
SSAO settings of `vtkRenderer`. The pass ignores `DepthFormat` and `VolumeOpacityThreshold`: volumes
do not write depth and are not occluded. The stage takes every depth below the far plane as geometry
of its renderer, so a renderer with `PreserveDepthBuffer` on and `PreserveColorBuffer` off is also
occluded by the depth the renderer before it left; restricting the occlusion to the pixels the
renderer drew is left to do.

## Shadows

With `vtkRenderer::SetUseShadows(true)`, `vtkWebGPUShadowMaps` gives each light that casts shadows
one layer of a depth texture array. It fits a camera to the bounds of the props that cast shadows,
along the light, and draws those props into the layer whenever a light or a prop is modified, with a
scene bind group that takes its transforms from the camera of the light. A prop that the camera of
the renderer does not see is synchronized first, as it still casts its shadow on what the camera
sees.

The layer is drawn in a render pass without color attachments. While the renderer draws shadows,
`vtkWebGPUPolyDataMapper` builds another set of pipelines next to those of the frame and of the
depth pass of a point selection: the same vertex shaders and depth state, no color targets, and a
fragment shader that keeps only what discards a fragment or moves it, the clipping planes, the
shape of round points and spheres and the coincident topology offset, with no colors, lights or
ids. A pipeline that needs none of these, such as one that draws the triangles of a mesh without
clipping planes, has no fragment stage at all. A Slang program is kept whole, as its hooks can
discard or move fragments; only its attachments are dropped. The renderer flag
`DrawingShadowMap` makes `RecordDrawCommands()` bind those pipelines. The actors of the
composite, glyph and image slice mappers are drawn by polydata mappers too. `DrawsDepthOnly()`
accepts those mappers, and not their subclasses, which can add shader code, such as a discard,
that these pipelines would leave out. `SetupGraphicsPipelines()` asks it too, and builds no
pipelines of the shadow maps for the actor of a subclass, whose shader replacements may depend on
the ones that these pipelines skip. The props of any other mapper, which binds pipelines with
color targets, are drawn in a second render pass on the same
layer, which keeps its depth, with color and selector attachments that have the formats of those of
the renderer and are never read.

### Translucent props

`vtkWebGPUShadowMaps::IsTranslucentOccluder()` finds the actors with translucent geometry that a
polydata mapper draws. While there are some, each light also gets a layer of two more arrays: a
depth array with the format of the maps, and an `rgba8unorm` array of transmittance. After the
opaque passes, two render passes draw the translucent occluders with
`RenderTranslucentPolygonalGeometry()`. The first one draws their depth into the depth layer with
the pipelines of the shadow maps, which write depth for these actors too, whether the frame does or
not. The second one clears the transmittance layer to white and draws them again, against the
depth of the opaque map, without writing it, with a fourth set of pipelines: one color target in
the transmittance format, blended by multiplication, and a fragment shader that writes
`(1 - a) * mix(1, diffuse_color, a)`, where `a` is the opacity of the fragment, as the frame
computes it, with the base color texture of a physically based actor. The Slang programs
write the same with `VTK_SHADOW_TRANSMITTANCE`, from the diffuse color of the fragment and the
alpha of its shaded color, once its hooks have run. Neither writes to the deep framebuffer. The
renderer tells the mappers which pass they draw with `DrawingShadowMap`. The batched mapper draws
its opaque blocks into the opaque maps and its translucent ones into the maps of the translucent
props, as the opaque and translucent passes of `vtkOpenGLBatchedPolyDataMapper` draw them: a block
is opaque when the actor has no translucent geometry, as one whose `ForceOpaque` is on, which
wins over `ForceTranslucent` in `vtkWebGPUActor`, or when `BatchElement::IsOpaque` (its opacity,
texture and scalars) says so, the actor's `ForceTranslucent` is off and it has no back face
property of an opacity below 1: the back faces of a block keep the opacity of that property, and
the maps of the translucent props draw the opacity of each fragment. An actor that the frame draws
into the deep framebuffer still draws its opaque blocks into the opaque maps, with the pipelines of
the shadow maps, which write depth. The maps of the translucent props depend on the colors of their
occluders, so the textures of those occluders, their images and their lookup tables redraw them.
An actor of opacity 0 is left out of both kinds of maps, which it would only stretch, unless
something else can give its fragments an opacity: a back face property, an opacity of a block in
the attributes of its composite or glyph mapper, shader code of its own, or a Slang program,
which a module or a specialization asks for as `UseSlangOn()` does
(`vtkWebGPUSlangInternals::IsRequested()`). `BatchElement::IsOpaque` and
the translucency of the actor are those of `vtkCompositePolyDataMapper`, which computes them again
when its input is modified, or when the image of the actor's texture becomes opaque or translucent,
not when a block of the input is modified in place; the frame uses the same ones to choose its
passes. `Configure()` updates the producers of the textures of the visible actors, and of the
parts of the visible assemblies, before it sorts the props into the maps, because `vtkTexture::IsTranslucent()` reads the image as its producer left it. The
helper of the glyph mapper always gets the pipelines of the maps of the translucent props: it
draws the blocks of a composite dataset with an actor of its own, which has the opacity of the
block, while the actor of the glyph mapper chooses the passes.

A receiver multiplies the opaque factor of each light by
`1 - attenuation + attenuation * mix(transmittance, 1, in_front)`, where `in_front` is the
percentage closer filter of the translucent depth layer, computed like that of the opaque map. A
surface in front of the nearest translucent occluder, as seen from the light, is not tinted,
whichever prop it is; a surface between two translucent occluders gets the light that both let
through. `sceneShadowColor()` in `wgsl/SceneShadows.wgsl` returns both factors as a color, and
the Slang surface program applies the translucent one to the irradiance of the light in `light()`,
before the `shadow()` hook, whose `visibility` is a fraction. `SceneShadow.translucent` tells
whether the maps of the translucent props are drawn, so that a light without them reads neither.
`vtkWebGPUShadowMaps::IsOccluder()` decides which props cast shadows. An assembly is drawn part by
part, with its keys and its matrices, so its parts that draw no depth are neither drawn nor
fitted.

Three limits remain. The camera of a light is fitted in world coordinates, but the props are lit in
view coordinates, through the model transform of the camera: a transform that scales one axis much
more than the others can widen the cone of a spot light beyond what a map in world coordinates
covers. The fragment offset described below is sized in world units too, so it does not follow a
transform that scales. And the fit uses the bounds that the props report on the host, which
geometry moved by a compute pipeline can leave.

| Data | Producer | GPU resource | Bound at |
|------|----------|--------------|----------|
| Shadow parameters, one per light, for 64 lights | `vtkWebGPUShadowMaps::WriteParameters` | `SceneShadows` uniform buffer | group 0, binding 11 |
| Shadow maps | `vtkWebGPUShadowMaps::DrawMaps` | depth texture array | group 0, binding 12 |
| Comparison sampler | `vtkWebGPUShadowMaps::Allocate` | `sampler_comparison`, linear, less or equal | group 0, binding 13 |
| Depth of the nearest translucent occluder | `vtkWebGPUShadowMaps::DrawTranslucentMaps` | depth texture array | group 0, binding 14 |
| Transmittance of the translucent occluders | `vtkWebGPUShadowMaps::DrawTranslucentMaps` | `rgba8unorm` texture array | group 0, binding 15 |
| Transmittance sampler | `vtkWebGPUShadowMaps::Allocate` | `sampler`, linear | group 0, binding 16 |

The scene bind group layout only has these bindings while the renderer draws shadows, as with image
based lighting, so a renderer without shadows binds what it did before. The translucent bindings
take placeholders while no translucent prop casts shadows. The parameters are a
uniform buffer of 64 entries, not a storage buffer: the fragment stage of a clipped composite
mapper with image based lighting already uses the eight storage buffers that some devices allow.
Lights after the first 64 cast no shadows. The pipelines
of every prop are keyed on it (shading feature `0x10`, and a comment in the Slang programs and the
deep framebuffer resolve). While the maps are drawn, a 1x1 placeholder takes their place in the
bind group. The fragment shaders of the lit props that receive shadows (feature bit 28) also look
the maps up: `sceneShadowColor()` in
`wgsl/SceneShadows.wgsl`, and `sceneShadowVisibility()` in the Slang surface program, scale each
light of the Phong and physically based lighting. Both move the fragment along its normal by about
the width of the filter before they look it up, instead of a depth bias in the pipelines that draw
the maps, which keep the depth state of those of the frame. A prop tells that it receives shadows with a bit of
`ActorRenderOptions.flags_2`.

`SceneShadow.view_to_shadow` takes the view coordinates of the camera of the renderer to the
texture coordinates and the depth of the map, so the parameters are uploaded every frame while the
maps are kept.
