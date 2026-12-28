# VTK::RenderingVolumeWebGPU

Volume rendering for the WebGPU backend. Two classes:

- `vtkWebGPUVolumeRayCastMapper`, an object factory override of
  `vtkGPUVolumeRayCastMapper` tagged with `RenderingBackend=WebGPU` so that
  `vtkObjectFactory` preferences pick between it and the OpenGL mapper. It
  prepares inputs; it does not draw.
- `vtkWebGPUVolumeRayCastCoordinator`, one per renderer, which gathers the
  inputs of every volume in that renderer and marches them together.

## Why a coordinator

Volume rendering only composites correctly when the volumes that share a ray are
sampled together. If each mapper drew its own volume in turn, each would
composite a finished image over the last, which is wrong wherever two volumes
occupy the same space and order dependent everywhere else. That is the reason
the OpenGL backend needs a `vtkMultiVolume` and refuses to let its inputs
overlap.

Here the volumes are brought back together at the renderer instead. Adding
several `vtkVolume` props is enough, each with its own mapper and its own
transfer functions, overlapping or not. Several inputs on one mapper still work
and join the same pass, and so does a `vtkMultiVolume`.

## How a frame is put together

The mapper does its work across three of the stages `vtkWebGPURenderer` runs
through.

| Stage | What happens |
| --- | --- |
| `SyncDeviceResources` | Tabulate the transfer functions, classify the volume into cells, and offer one contribution per connected port to the coordinator of the renderer. |
| `RecordingCommands` | Hand the volume to `vtkWebGPURenderer::AddPostRasterizationProp`. |
| `RenderPostRasterization` | Whichever volume arrives first has the coordinator decide which bricks to keep resident, write the uniforms, build the bind group around the finished depth buffer, and record one ray casting pass for all of them. The rest find the work already done. |

The mapper keeps what belongs to one input: the tabulated transfer functions,
the cell classification, and the ability to hand over the voxels of any one
brick. The coordinator keeps what the pass shares: the brick pool, the page
table, the transfer function texture arrays, the cell buffer, the parameter
buffers, the bind group and the pipeline. A contribution
(`Private/vtkWebGPUVolumeRayCastContribution.h`) is how one crosses to the
other, and carries a time stamp so that layers and cells that did not change
are not uploaded again.

Notice which way the voxels travel. The mapper never uploads a volume; it
answers for one brick when asked. Deciding what is worth having on the device
needs the camera and the memory budget, which the coordinator has and the mapper
does not, so residency is the coordinator's to decide and fetching is the
mapper's to answer.

Settings that describe the march rather than a single volume, the blend mode
above all, are handled specially. When volumes do not overlap (based on their
bounding boxes), each can use its own blend mode. When volumes overlap, they
must all use the same blend mode - an error is reported if they don't, since
overlapping volumes with different blend modes cannot be composited correctly.
Everything that is genuinely per volume, including clipping planes, transfer
functions, and shading parameters, lives in the per volume parameters.

Nothing is drawn in the main render pass. That pass owns the depth attachment,
and the ray march has to read the depth the opaque geometry left behind in order
to stop rays at surfaces, which a pass cannot do with an attachment it is still
writing to. Waiting until the main pass has been flushed also means the volumes
are composited over a finished frame.

## The shader

`wgsl/VolumeRayCast.wgsl` holds both stages.

`slang/vtkVolumeRayCastSlang.slang` is the same program in Slang, and
`slang/vtkVolumeCellClassificationSlang.slang` the cell classification. Both build on SlangKit's
`slangkit_volume` module. A pass of one volume with a single scalar component, and no two
dimensional transfer function, label map, slice or per volume blend mode, is marched by the
module's `marchVolume`, with the brick pool, transfer functions, cells, cropping, masking and
shading handed to it through the module's interfaces. Any other pass follows the WGSL march,
assembled from the same module's pieces. The pipeline constants keep their WGSL names and are set
by id on the Slang programs.

The pass compiles them through SlangKit when the global switch
(`vtkWebGPUShaderProperty::SetGlobalUseSlang`, or `VTK_WEBGPU_SLANG=1`) or the shader property of
any volume in the pass (`UseSlang`, a Slang module or a specialization) asks for it, since one
pipeline draws every volume. With their default types they render like the WGSL programs; if one
fails to compile, the pass reports the error once and uses the WGSL.

### Shader hooks

The ray caster has one type parameter, `H : IVolumeShaderHooks`, the interface of
`slangkit_volume` for a user's module. A volume's `vtkWebGPUShaderProperty` selects the type with
`SetSlangSpecialization("IVolumeShaderHooks", ...)`, and `DefaultVolumeShaderHooks`, which changes
nothing, is used otherwise. Both marches call the type at the same points of a sample:

| Method      | Runs                                                              |
|-------------|-------------------------------------------------------------------|
| `clip()`    | Before a sample is read, in every blend mode; `false` skips it    |
| `opacity()` | After the opacity transfer function, before the step correction  |
| `color()`   | After the color transfer function, on samples that are not clear |
| `scatter()` | For each light that the volumetric model lights a sample by      |
| `lit()`     | After lighting                                                    |
| `output()`  | Once per ray that the volumes cover, on its composited color      |

`opacity()`, `color()` and `lit()` run where a sample is classified: when compositing, on an
isosurface and on a slice. The intensity projections and the additive and average blend modes
call `clip()` and `output()` only. An isosurface is found between two samples that `clip()` both
keeps, so none is drawn across the samples it rejects. The opacity of a label of a label map does
not pass through `opacity()`. `VolumeSample::gradient` is the gradient of the scalar when the march computed one,
for lighting or for gradient opacity, and zero otherwise: an isosurface or a slice that is lit by
the gradient of the opacity (`ComputeNormalFromOpacity`) computes none.

`marchVolume` takes the type as an argument. The WGSL-shaped march calls it through
`hookSample()`, `hookOpacity()` and `classify()`: with independent components `opacity()` runs
once per component, and `color()` and `lit()` once on the color the components blend into.

The fields of the type are one more bind group, group 1, laid out by
`vtkWebGPUSlangParameterBlocks` as for the polydata mappers: plain fields in a uniform buffer
(`hookBlock`, binding 32), set from the fragment custom uniforms named `hooks.<field>`, and
textures and samplers in the same group, set with `SetSlangTexture`. A type without fields has no
second group. The pass keeps one compiled program per module, set of types and output kind, and
the pipeline key holds the program and the layout of the group.

One program draws every volume of the pass, so the types of the first volume that selects one
for `IVolumeShaderHooks`, with the values of that volume's shader property, apply to all of them;
that volume's mapper warns once when two volumes select different types. A type selected for
another interface counts for nothing, and the mapper of the volume that selects it warns once.
Either warning comes again when what it warns of goes away and is selected again. A property
with search paths compiles again whenever it is modified, since the files it imports are not
watched: the program it compiled before is dropped and SlangKit reads the imported files again.
Another property that selects the same keeps its own program.
`VolumeSample::volume` is the index of the volume in the pass. A module or type that does not
compile reports an error through that volume's mapper and the default types are used. The
ray caster is written for a `slangkit_volume` whose `kVolumeInterfaceVersion` is 3 and whose
`kVolumeInterfaceRevision` is 1 or more. An older one has no `scatter()`, no
`IVolumeShaderHooks` at all, or draws an isosurface across the samples that `clip()` rejects,
and another version changes what the ray caster uses. A SlangKit from before the revisions,
which has no `kVolumeInterfaceRevision`, is not taken either, whatever its version. The ray
caster then fails to compile, the error says so, and the WGSL shaders draw the frame. A module
that Slang compiles into WGSL that WebGPU does not take, such as one that samples a texture with
`Sample()` where only `SampleLevel()` is allowed, declares an integer texture, or has more
textures than the adapter binds, is found when the bind group of its fields and its pipeline are
created inside a validation error scope: the mapper reports what WebGPU said and the default
types are used. A rejection of the bind group is kept with the property and tried again when
the property or what one of its textures binds changes, as it does with the texture's input, and
on another device.
WGSL that is turned down is kept with the program. A pipeline that is turned down is kept by its
key, which holds the layout of the fields, so the types are used again once the property binds
textures and samplers that make a pipeline WebGPU takes.
The default types that cover for a module are the program of a pass without hooks, compiled
without `VTK_VOLUME_HOOKS_SELECTED`. A texture
field without a texture warns, and the frame is drawn with the WGSL shaders. The cell
classification program takes no customization, so the cells that the transfer functions empty are
skipped before any hook runs, also where another volume of the pass keeps the ray from skipping
(the default types still sample them there, as the WGSL ray caster does).
For a `vtkMultiVolume` the shader property is that of the `vtkMultiVolume`, as in the OpenGL
mapper, not those of the volumes on its ports. The program of a selected type is compiled with
`VTK_VOLUME_HOOKS_SELECTED`, which turns off the cell skipping of the maximum and minimum
intensity projections: their bound counts on samples that `clip()` may hide.

With volumetric scattering the types shape the shadows as well. The light pass and the last
stretch that the march follows towards a light call `clip()` and `opacity()` on every sample a
light goes through, so what `clip()` rejects and what `opacity()` lets through casts no shadow.
There `VolumeSample::t` is the distance of the sample from where the camera's ray to it starts,
`step` is the length the sample stands for along the light's ray, and `values` and `normalized`
are filled; `color` is not, and neither is `gradient`, which the march has not filled in either
when it calls `opacity()`. `lit()` runs after the volumetric model, so it has the last word on a
sample's color.

`scatter()` has a say in the volumetric model itself. The march builds a `VolumeScatter` with
SlangKit's `volumeScatter()` and hands it to `scatterLight()`, which calls `scatter()`, once for
each light and each of the four octaves a sample is lit by. `sample` is the sample as `color()`
left it, `lightIndex` the light, `lightDirection` and `viewDirection` the ways from the sample to
the light and to the eye, `cosine` the cosine of the angle the light turns by to get to the eye,
1 for light that goes straight on, and `order` the octave, 0 for the light that comes straight
from the light. `anisotropy` is the `ScatteringAnisotropy` of the volume's property as the octave
has it, `phase` what SlangKit's Henyey-Greenstein function makes of it, 1 for a volume that
scatters evenly, and `transmittance` how much of the light gets to the sample in that octave.
What `scatter()` leaves in `phase` and `transmittance` is multiplied into the light, `phase` no
less than 0 and `transmittance` from 0 to 1. So a type can put another phase function in place
of the mapper's, or deepen or lift the shadows, per light and per octave. `scatter()` runs in
the fragment stage only: the light volume holds what `clip()` and `opacity()` made of the way to
the light, and `scatter()` sees it once it is read. The WGSL ray caster has its own copy of the
phase function, which draws what the default types do.

The fields are bound to the compute stage too. A type may make a shadow of
anything it is handed, the camera and its own fields included, so with a selected type the lights
are followed again for every frame. A pass that scatters is drawn by the WGSL-shaped march, since
`marchVolume` does not hand its shading how much the ray has been through, which is what is left
of the light of the camera.

The light pass is a program of its own, compiled from the same module and the same types when a
frame first has a light to follow. The program that draws has no compute entry point, so a type
that does what only a fragment stage can, `discard` in `opacity()` say, draws as it always did.
No light pass can be made of such a type: with the volumetric model asked for it still draws,
without scattering, and the coordinator says so once.

The vertex stage draws the world space box that bounds every input, keeping the
faces that point away from the camera so that one ray is cast per covered pixel
even when the camera is inside the box. When the near plane cuts into the box
the faces stop covering the viewport, and the mapper switches to a full screen
triangle instead.

The fragment stage rebuilds the ray by unprojecting the pixel at both ends of
the clip volume, which works for parallel and perspective cameras alike and
parameterises the ray by world distance from the near plane. That parameter is
shared by every input no matter how each one is placed, which is what lets
overlapping inputs be composited correctly: at each step the shader collects the
inputs that contain the current point, blends them as media that share it, and
composites the result once.

## Bricks, and how a volume reaches the device

A volume that is drawn alone and fits in `BrickPoolSizeMB` megabytes is kept
whole: one texture, a texel to a voxel, bound where the pool of its kind would
be. Nothing is copied into bricks on the way, most arrays are sent from where
they lie, and a sample is one read with no page table to ask first. A volume
that is streamed, that has voxels hidden, that is larger than the budget or
than 2048 voxels along an axis, or that shares the pass with another volume is
cut up as described below. Setting `VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE` in the
environment cuts every volume up.

Any other volume is cut into bricks of
`vtkWebGPUVolumeRayCastCoordinator::PoolBrickSize` voxels a side, the bricks that
are resident live in one shared pool texture
(`Private/vtkWebGPUVolumeBrickPool.h`), and a page table says which pool slot
holds which brick. There is one pool per way of storing scalars, eight bit and
float among them, so how many volumes a pass can hold is a question about the parameter
buffer rather than about texture bindings, and how much data they hold is a
question about the pool budget rather than about any single texture.

Each slot carries a one voxel apron around its brick, taken from the brick's
neighbours. That is what makes the cutting invisible: the eight texels the
filter reaches for always land inside a single slot, so one page lookup serves
the whole interpolation and a brick boundary reads exactly what a single large
texture would have read. It is also what lets the pools be filtered in hardware
rather than interpolated by hand - VTK asks its WebGPU device for
Float32Filterable, so every format a pool uses can be sampled directly.

A single component of sixteen bit integers, signed or not, is stored as its two
bytes in a two channel eight bit pool. Each byte is filtered on its own and the
shader puts the integer back together, which gives what filtering the integers
would have given because the filter is a weighted sum. That halves what such a
volume takes to upload and to keep against the float pool, without asking the
device for a sixteen bit normalized format it may not have. Setting
`VTK_WEBGPU_VOLUME_NO_SHORT_POOL` in the environment sends such volumes to the
float pool instead, for a device that filters bytes too coarsely for this.

The pool holds `BrickPoolSizeMB` megabytes at most, and grows only as far as the
volumes in the scene actually need. When they need more than that, the bricks
nearest the camera and inside the view frustum are the ones kept: bricks are
sorted by distance, what is already resident is claimed before anything is
evicted, and slots are recycled least recently used first, never taking one the
frame being drawn has already claimed. A brick that is not resident is stepped
over rather than read, and `MaximumBricksPerFrame` caps how many arrive per
frame, so a volume larger than the pool draws immediately and fills in over the
frames that follow. `GetComplete()` says whether the last frame got everything
it asked for.

## Streaming, and never reading a volume whole

Residency decides what is kept on the device out of a volume that has been read.
Streaming asks the question one stage earlier: what is worth reading at all.

When the source of an input publishes
`vtkStreamingDemandDrivenPipeline::CAN_PRODUCE_SUB_EXTENT()` and the volume is
larger than the mapper's `StreamingThresholdMB`, the input is never updated
whole. `vtkVolume::RenderVolumetricGeometry` calls `Mapper->Update()` before
every render, so the mapper overrides `ProcessRequest` and answers
`REQUEST_UPDATE_EXTENT` for a streamed port with an empty extent, which asks the
pipeline for nothing. Bricks are then fetched one at a time as the coordinator
claims them, each by an `Update(port, requests)` over that brick's extent grown
by its apron.

What that costs is knowing the volume before reading it. The scalar range, which
the transfer functions are tabulated over, has to come from the source's
`vtkDataObject::FIELD_RANGE()` rather than from the array; without one the
transfer functions' own range is used and a warning is issued. Cell
classification cannot be done up front either, so cells start out unknown and
are classified as the bricks covering them arrive. An unknown cell is treated as
full - opacity 1, varying - so the march is conservative until it knows better,
and the frame after a brick lands is the one that sees its cells. That is why
`GetComplete()` stays false for a frame after the last brick.

An input with a mask, a second transfer function axis array, cell scalars or
ghost arrays is read whole however large it is: the first two are whole volumes
of their own, and the last two are defined against a whole grid. A mask and a
second axis show in the pipeline's metadata; cell and ghost arrays do not, so a
single voxel is read first and what that probe finds decides whether the input
is streamed at all. A refusal lasts until something upstream of the input
changes, at which point it is asked again.

## Interpolation, and the finished colour

`vtkVolumeProperty::InterpolationType` picks between reading the nearest voxel
and interpolating between the eight around it. Nearest does not need a sampler
of its own: landing the sample exactly on a texel centre puts all of the
filter's weight on one texel, which is the same thing for less. Note that
vtkVolumeProperty starts at nearest, not at linear.

`vtkGPUVolumeRayCastMapper::FinalColorWindow` and `FinalColorLevel` put a window
and level over the finished colour, as a scale of one over the window and a bias
of a half less the level over the window. The colour is premultiplied by then,
so the bias is weighed by the alpha it was multiplied through by. Like the blend
mode these describe the pass rather than one volume, so the primary input
settles them.

## Finding empty space

Where a volume is empty is a finer question than what is worth keeping on the
device, so it is asked at a different scale. Each input is measured in cells of
the mapper's `BrickSize` voxels, with a voxel of overlap so a cell also covers
what interpolation produces inside it. Whenever the transfer functions change,
every cell is classified into the largest opacity the functions map it to and
how much it varies, using a sparse range table over the opacity table so the
classification costs one lookup per cell rather than a scan. The shader reads
that classification to jump over cells that map to nothing and to choose a step
between `MinimumSampleDistanceFactor` and `MaximumSampleDistanceFactor` times
the base distance. The coordinator reads it too: a brick is left out of the pool
only when every cell in it is empty.

Opacity is corrected for the distance a step actually travels, so a cell of
uniform material composites to the same colour however coarsely it is crossed.
The intensity blend modes weigh every sample equally and only mean what they say
when the samples are evenly spaced, so adaptive sampling is bypassed for them -
and so is dropping empty bricks, because those modes look at the scalars rather
than at what the transfer functions make of them.

## Volumetric scattering

`VolumetricScatteringBlending`, `GlobalIlluminationReach` and the property's
`ScatteringAnisotropy` mean what they mean for `vtkOpenGLGPUVolumeRayCastMapper`:
a sample that is shaded and composited is also lit by how much of each light
gets to it through the volumes, weighed by a Henyey-Greenstein phase function,
and the blending says how much of that takes the place of the gradient shaded
colour. What differs is how the mapper finds out how much light gets there.

The OpenGL mapper casts a ray towards every light from every sample. Here each
light is followed through the volumes once, into a *light volume*, and a sample
looks the answer up. The light volume is a 3D texture in a space of the light's
own, where its rays are the lines along which only the third coordinate
changes: a shear of the box of the volumes for parallel rays, a perspective
from where the rays start for a light that is a point, and for the default
lighting under a perspective camera, which shades from the camera. A column of
the texture is then one ray, and `lightMain`, a compute entry point of the same
shader module as the march, walks one column per invocation and stores in each
texel how much of the light is left there. Being in the same module it samples,
classifies, clips, crops and masks with the functions the march uses, so what
casts a shadow is what is drawn. The texture is `rgba16float`, which every
device can both write from a compute pass and filter, with one light to a
channel: four lights share a slab, and a scene with five or six gets a second
slab stacked on the first.

A texel holds what gets through from as far back as the reach, not from the
light, so a short `GlobalIlluminationReach` forgets what a ray went through
longer ago. The reach follows the curve the OpenGL mapper has, from one sample
distance, which is the default, to the diagonal of the box.

Each mapper asks for the model and for a reach of its own. A volume whose
mapper leaves `VolumetricScatteringBlending` at 0 is drawn by the surface model
alone and still casts its shadow on a volume that asks for the model. There is
one light volume for the pass, so it holds the furthest reach any of the
mappers asks for: a volume whose reach ends within what the march follows
itself gets no more than that, and one that reaches further, but less far than
another, gets the reach of the other.

The light volume has a texel for the finest voxel along the diagonal of the box
when that fits in 64 MB, and as many as fit otherwise: 203 a side for up to
four lights, 161 for more. That is coarser than what stands right in front of a
sample, the surface the sample belongs to above all, and a lookup alone leaves
bands where a surface cuts across the slices. So the march follows the last
slice and a half of the way itself, and no less than one sample distance, in up
to three samples that start half a step towards the light, which is where the
OpenGL mapper's own ray starts to count, and takes the rest from the light
volume. What it follows ends at the light. With that, single scattering
is within a couple of grey levels of the OpenGL mapper for a directional light,
for the default lighting and for a short reach.

Two cases need no light volume at all, and get none:

- A reach that ends within what the march follows itself, as the default reach
  of one sample distance does. One sample towards each light is all it takes.
- The default lighting with a `GlobalIlluminationReach` of 1 on every mapper
  that asks for the model. That lighting shades from the camera, so its light
  gets to a sample the way the ray does, and what is left of it there is what
  is left of the ray: one minus the opacity the ray has gathered. This costs
  nothing and moves with the camera for free. A shorter reach forgets what the
  ray went through longer ago, which the march does not keep, so that goes
  through the light volume from where the camera is. So does a renderer in
  which some volume is not composited, since an isosurface stops a ray and
  casts no shadow, and one whose volumes reach nearer than the near plane,
  since a ray starts at that plane and the light at the camera.

The picture is not the OpenGL mapper's all the same, for these reasons:

- Light is taken to have been scattered more than once. The light that reaches
  a sample is added up over four octaves, each going through half as much of
  what is in the way, half as strong and with half the anisotropy, and divided
  by the sum of the strengths so that light with nothing in its way is as
  bright as before. Shadows are lifted and self shadowed surfaces are brighter,
  the way light that arrives by way of the surroundings makes them.
  `SCATTERING_OCTAVES` of 1, with `SCATTERING_STRENGTHS` of 1, is single
  scattering.
- A shadow is as sharp as the light volume, which is filtered. Its edge is
  about a texel wide, and wider far from a point light that is close to the
  volumes, whose rays spread.
- Every volume that is composited stands in the way, also in the way of
  another volume. The OpenGL mapper casts shadows from its first input only.
- Scattering stays on while the scene is interacted with. The OpenGL mapper
  turns it off below one second of allocated render time.
- A positional light with a cone of more than 90 degrees is a point light to
  the volumetric model as it is to the surface model. The OpenGL mapper's
  volumetric model applies the spot exponent to it anyway.
- A point light in among the volumes has a light volume within sixty degrees of
  the line from it to the middle of the box. A sample outside of that follows
  the rest of the way to the light itself, in eight samples however long the
  way is, so its shadows are coarser: something thin may be stepped over, and
  what a sample lands in counts for the whole of its step.

The lights are only followed again when something they meet has changed: the
lights, the furthest reach, the volumes, their matrices, the tables of their
transfer functions that hold an opacity, clipping, cropping and masks, and
which bricks are resident. The camera is not among those, and neither are the
colours of a volume, its lighting coefficients or its `ScatteringAnisotropy`,
which change what a sample makes of the light and not what gets to it. So
orbiting a scene with its own lights costs no light pass. That takes the
bricks the camera does not see: a frame with a light volume wants every brick
that is not empty, the ones in the view frustum first and the rest after them,
so that what is out of sight casts its shadow too and the camera turns no
brick out of the pool. When the pool cannot hold them all, the ones in sight
are the ones it keeps, and a shadow from out of sight may be missing. The light
of the camera moves with it, so when it does go through the light volume it is
followed again for every frame the camera moves in. When there is nothing to
follow the lights with, because the light pass of a Slang program was turned
down, the frame is drawn without scattering and the coordinator says so once.

What that comes to, for the shaded 512 x 512 x 256 volume of 16 bit integers
that the rendering benchmarks draw, at 1000 x 800 on an RTX A5000 with the
camera orbiting, in milliseconds a frame:

| Lights and reach                        | OpenGL | WebGPU |
|-----------------------------------------|-------:|-------:|
| No scattering                           |    3.8 |    3.7 |
| Default lighting, default reach of 0    |    4.2 |    4.0 |
| Default lighting, reach 1               |    114 |    3.7 |
| Default lighting, reach 0.5             |     71 |    7.3 |
| One directional light, reach 1          |    126 |    5.5 |
| One directional light, reach 0.5        |     79 |    5.4 |
| One point light, reach 1                |    143 |    5.3 |
| Two directional lights, reach 1         |    277 |    7.1 |

The first frame that scatters through a light volume also creates the pipeline
of the light pass, which costs about what creating the pipeline of the march
does.

The light volume is binding 5 of the pass's bind group for the march, and
binding 18, as a write only storage texture, for the light pass. No pass may
write the texture it reads, so each of the two has a bind group of its own in
which the binding it has no use for holds a stand in. The scalar opacity and
the gradient opacity share one texture, in its red and green channels, so the
march binds twelve sampled textures with the light volume, of the sixteen a
stage may bind by default. That leaves four for the textures of a selected
Slang type, as many as before there was a light volume.

The coordinator's `NumberOfLightPasses` counts the light passes it has
recorded, which is how the tests tell a frame that reused the light volume from
one that built it.

## Limits

- Twelve volumes per renderer per pass, set by how many the shared parameter
  buffer describes. Anything beyond that is not drawn, with a warning. This is a
  limit on how many volumes, not on how large they are.
- Six lights per renderer, six clipping planes per volume and sixteen iso
  values. These are the lengths of fixed arrays in the shader's uniform
  buffers, and of the arrays a ray keeps while it marches. A scene that asks for
  more gets the first ones, with a warning. Raising a limit means changing the
  constant in `wgsl/VolumeRayCast.wgsl` and its twin in
  `vtkWebGPUVolumeRayCastCoordinatorInternals.cxx`.
- Rectilinear grids and reduced image sample distances are not implemented.
