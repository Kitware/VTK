# VTK::RenderingImageWebGPU

Image slicing for the WebGPU backend. One class:

- `vtkWebGPUImageResliceMapper`, an object factory override of
  `vtkImageResliceMapper` tagged with `RenderingBackend=WebGPU`. It slices a 3D
  image in the fragment shader instead of reslicing it on the CPU.

## Class hierarchy

`vtkImageResliceMapper` used to be a leaf. It had no subclass per backend
because it does not draw: it reslices on the CPU with `ImageReslice` and hands
the result to `SliceMapper`, a `vtkImageSliceMapper` that the object factory
replaces with `vtkOpenGLImageSliceMapper` or `vtkWebGPUImageSliceMapper`. That
is still how the CPU path gets on the screen.

`vtkImageResliceMapper::New()` now asks the object factory too, and this module
registers `vtkWebGPUImageResliceMapper` as its override. The subclass inherits
both members. When it slices on the GPU it takes the cut polygon from
`SliceMapper` through `GetSlicePolygonPoints()`, and it leaves `ImageReslice`
configured for the slice but does not execute it. When it falls back to the
CPU, or finds itself in a renderer that is not a `vtkWebGPURenderer`, `Render()`
calls the superclass and both members do what they always did.

An application that does not link this module has no override registered, so
`New()` returns a `vtkImageResliceMapper` as before.

## How a frame is drawn

`vtkImageResliceMapper` already computes everything about a slice that does not
depend on how it is drawn: the slice plane, the matrices between slice, data and
world coordinates, and the polygon that the plane or the slab cuts from the
bounds of the image. The WebGPU mapper keeps all of that and replaces what
follows.

1. The scalars are uploaded once per render window as a 3D texture, and again
   when they change.
2. The polygon is drawn in slice coordinates. Its points travel in the uniform
   buffer and the vertex shader picks them by vertex index, so the draw call
   always has the same number of vertices and can stay in the render bundle of
   the renderer while the slice moves.
3. Each fragment turns its slice coordinates into a texel index with one
   matrix, reads the voxels around it with `textureLoad`, and interpolates and
   composites them the way `vtkImageReslice` does.
4. The result goes through the window and level or the lookup table, which is
   a small texture. A `vtkLookupTable` has one texel per entry and is indexed
   the way the class indexes its table. A `vtkColorTransferFunction` made of
   straight segments in RGB is sampled on a regular grid that contains its
   nodes and interpolated linearly, which reproduces it.

The matrices are composed in double precision on the CPU, relative to the
middle of the polygon, and only then converted to 32 bit floats. An image far
from the origin loses nothing that way.

## Why `textureLoad`

WebGPU has no filterable 16 bit normalized format in its core, and filtering 32
bit floats is an optional feature. Reading texels and interpolating them in the
shader needs neither, so integer images stay in integer textures of their own
width: a 16 bit volume takes two bytes per voxel and keeps its exact values in
the texture. It also gives the cubic kernel and the border handling of
`vtkImageInterpolator`, which hardware filtering does not have, and weights
with the full precision of a 32 bit float.

From the texture on, the shader works in 32 bit floats, where the CPU works in
doubles. A float carries 24 bits, so it holds a value to one part in 2^24 of its
magnitude. The colors come out within a step of those of the CPU, a step being a
level of gray or an entry of the lookup table, as long as the largest magnitude
among the values, the window and the level, counted in steps of the window,
stays within 2^24. 16 bit values under a window one unit wide just fit. 32 bit
integers beyond 2^24 and doubles far from zero under a narrow window do not, and
go to the CPU. A window of zero is a threshold, whose step is one unit.

## Render bundles and passes

A `vtkImageStack` renders each of its images up to three times per frame, as a
matte, a color and a depth pass. All the uniforms of a frame are written before
any of it is drawn, so nothing that differs between two draw calls can live in
one buffer. Every prop that uses the mapper therefore has its own uniform
buffer, bind group and lookup table texture, per renderer and per kind of pass.
The image texture and the pipelines belong to the render window and are shared
by all of them.

The draw call is recorded into the render bundle of the renderer when there is
one. The bundle has to be recorded again in three situations, and each is
noticed in a different place:

- The pipeline or the bind group of a draw call changes. The mapper sees that
  when it prepares the draw call.
- The draw calls of a renderer change order, as when the layers of a
  `vtkImageStack` are swapped. Each draw call remembers the one prepared before
  it in the renderer and compares.
- A draw call the bundle holds is destroyed, with its prop or its mapper. The
  bundle is invalidated then, since it retains what its draw calls use.

One case needs no new recording but would leave a stale image: a mapper that is
no longer called. That happens when its prop is hidden or taken out of a
`vtkImageStack`, which the renderer does not watch, and when its input becomes
empty. The mapper observes the `StartEvent` of the renderers it draws in and
switches off every draw call their bundles hold, by writing a polygon without
points into its uniforms. Preparing the draw call switches it on again. Both
writes are in place before the frame is submitted, so a draw call is drawn
exactly in the frames in which its mapper was called.

A render window can be given another device with
`vtkWebGPURenderWindow::SetWGPUConfiguration()`. The window releases the props
its renderers hold at that moment, which does not reach a slice that is out of
its `vtkImageStack` or out of the renderer just then. The mapper therefore
keeps the device its resources were made with, and drops them when the window
has another one, before it writes a buffer or prepares a draw call.

A renderer can be destroyed while a slice it drew lives on, as when the slice
was taken out of its `vtkImageStack` first. Nothing tells the mapper then. It
keeps what it noted about a renderer under the address of the renderer together
with a weak pointer, and starts over when the two no longer agree, since a new
renderer may get the address of the one that is gone. `vtkWebGPUPolyDataMapper`,
which draws the CPU slice, does the same for the renderers it has drawn in.

When the image changes its size or its type, the texture is replaced. The old
one goes first, so that the two need not fit the device side by side: the mapper
invalidates every render bundle that recorded a draw call with it, which
releases the bundle and what it retains, and then releases its own handles. The
texture is not destroyed. A renderer that drew earlier in the same frame has
already encoded a draw call that names it, and a frame that names a destroyed
texture is refused as a whole. Such a draw call keeps the old texture alive
until the frame is submitted, so a refusal of the new one may only mean that
the two did not fit together. The mapper therefore asks again, and gives up on
a texture only when a renderer has been refused it in two of its frames.

With `Streaming` the part of the image a slice needs changes its size as the
slice moves, often by a voxel or two. The texture for it is made larger than
the part, by an eighth or by 16 voxels along each axis and at most to the size
of the whole image, and taken again as long as the next part fits in it and it
holds no more than twice what the part would take. The part goes into its
corner, and the shader reads no further than the part reaches.

Voxels that change in an image of the same size are written into the texture
that is there, and so are the colors of a lookup table that keeps its width. A
table whose range is all that changed keeps its texture as it is: the range
says where the entries are read, which is in the uniforms. That matters when
the images of a `vtkImageStack` share a table under different windows and
levels, since each of them sets the range of the table in turn.
Such a write is carried out at once, while the draw calls of a frame wait until
the window submits them. A mapper that two renderers of one window draw can
have its image or its table changed between the two, in an observer of the
second renderer. The first renderer has encoded a draw call that reads the
texture by then, and would show the new contents. The mapper therefore notes
on each texture for which command encoder of the window a draw call that reads
it was last prepared or recorded. The window has that encoder until it submits
the commands. While it does, changed contents go into a new texture and the
earlier draw call keeps the one it was prepared with. Otherwise the write is
made in place. The note is kept with the texture because the draw call may be
gone before the frame is submitted, with its prop, and it is renewed when the
draw call is recorded because `vtkWebGPUComputeOcclusionCuller` submits a part
of the frame between preparing and recording.

Props that share a mapper share its slice. `vtkImageResliceMapper` computes the
slice plane and the polygon once per update, not once per prop, and that holds
for the CPU path too. A prop that the renderer reaches more than once in a
frame, as one that is in two `vtkImageStack` objects, has a draw call for each
time. The draw calls of such a prop are told apart by the prop of the renderer
that calls the mapper, the `vtkImageStack` here, and not by counting the calls.
A renderer may record its props more than once after preparing them once, and
need not visit the same props each time: with `vtkWebGPUComputeOcclusionCuller`
it draws the props of the previous frame ahead of the others, and then all that
are left. When a `vtkRenderPass` is set on the renderer, the pass calls the
props as the frame is recorded. `vtkDefaultPass` and its subclasses name each
prop with `vtkRenderer::SetCurrentProp()` before they call it, so the mapper
still knows its caller. A pass that calls the props without naming them gets
the draw calls in the order the renderer prepared them in, which is only right
when it calls every prop that shares the slice.

The gate in front of the GPU path names the classes whose results the shader
reproduces: `vtkImageResliceToColors`, `vtkImageInterpolator`, `vtkLookupTable`,
`vtkWindowLevelLookupTable` and `vtkColorTransferFunction`. A subclass of one of
them may do anything, so it goes to the CPU.

## Selection

The fragment shader writes what `vtkWebGPUHardwareSelector` reads: the id of
the point or of the cell of the image in the middle of the slab, and the id of
the prop. The prop is the one the renderer holds. For an image in a
`vtkImageStack`, in an assembly or in a `vtkLODProp3D` that is the stack, the
assembly or the `vtkLODProp3D`, and the mapper asks
`vtkWebGPURenderer::GetCurrentPropId()` which of its props the renderer is
drawing. The mapper accepts that prop when it holds the slice among its images
or parts, or is registered as a consumer of the slice, which is how a
`vtkLODProp3D` keeps its levels of detail. A stack is selected through its
active image, so the other images write no ids. Neither do the background
around the image, the backing, and a voxel without any opacity.

The ids are 32 bit integers that the selector reads as `int`. An image with
more points than that, which `Streaming` makes possible, can only be selected
in its first layers along z, where the ids fit.

## Checkerboard

`vtkImageResliceMapper` cuts the checkerboard of the property out of the image
its reslice filter makes, which it only does when the slice faces the camera,
is resampled to the pixels of the screen, and `SeparateWindowLevelOperation` is
off. The shader draws the checkerboard in that case and in no other, and hides
the same squares of the background when the mapper fills it in.

The squares are where `vtkImageResliceMapper::CheckerboardImage()` puts them,
so that a prop that changes between the two paths keeps its pattern. That
function starts the pattern at the focal point in slice coordinates and then
subtracts the origin of the reslice output. Since the output carries a
direction matrix, that origin is a point in data coordinates, and the two only
agree when the slice is aligned with the axes of the image. For an oblique
slice the pattern is therefore shifted, on the CPU and here alike. If
`CheckerboardImage()` is corrected, the term `firstPixel - outputOrigin` in
`FillUniforms()` has to go with it.

## Where the result differs from the CPU

Within what the shader does, the colors are those of the CPU to a level of gray
or an entry of the table, apart from three things.

- The shader samples the image once per pixel of the screen whatever
  `ResampleToScreenPixels` says, and `AutoAdjustImageQuality` switches that
  option off while the view is being interacted with. Without it the CPU
  reslices the image at its own resolution and the slice mapper stretches the
  result over the screen, interpolating the colors between voxels. Here cubic
  interpolation stays cubic between voxels, and a lookup table with few entries
  shows its bins with sharp edges where the CPU, with linear or cubic
  interpolation, blends the colors of neighboring voxels.
- The arithmetic is in 32 bit floats. See "Why `textureLoad`".
- A NaN voxel whose weight is zero is left out of the sample, as
  `vtkImageInterpolator` leaves it out in linear interpolation and on slices
  aligned with the image. Its cubic interpolation on other slices multiplies
  such a voxel by its weight, which gives NaN, so there a NaN can reach a voxel
  further on the CPU. A shader cannot rely on NaN arithmetic to do the same.

## What falls back to the CPU

The mapper calls the superclass, which reslices on the CPU, when the shader
could not give the same result:

- `UseGPUReslice` is off.
- The interpolator is not a plain `vtkImageInterpolator`, or it selects some of
  the components. A `vtkImageInterpolator` set with `SetInterpolator()` is
  fine: `vtkImageReslice` sets its mode, its border and its tolerance.
- The reslice filter is a subclass of `vtkImageResliceToColors`.
- The lookup table has a logarithmic scale or indexed lookup, or is a
  `vtkLookupTable` with more entries than a texture of the device is wide, or
  a subclass of it other than `vtkWindowLevelLookupTable`.
- The lookup table is a `vtkColorTransferFunction` that does not interpolate in
  RGB, has a midpoint or a sharpness, or whose nodes do not lie on a regular
  grid that fits a texture. Other subclasses of `vtkScalarsToColors` always go
  to the CPU.
- The image has more than four components, or exceeds `maxTextureDimension3D`.
- 32 bit floats do not resolve the values within the window, as described under
  "Why `textureLoad`".
- The slab takes more than 4096 samples. Compositing fewer would shorten the
  slab.
- The reslice filter was given a transform, reslice axes other than the
  identity, a stencil, a scalar shift, an output format other than RGBA, an
  output dimensionality other than 3, an information input, or the wrap,
  mirror or automatic cropping options.
- `Streaming` is on and the mapper is shared by several props or renderers,
  since the texture then only holds the part of the image one slice needs. A
  prop that is hidden, or was not drawn in the last frame of its renderer, does
  not count.

The choice is made per prop and per frame. `GetGPUResliceActive()` reports the
path of the last call to `Render()`. When the last prop that draws the image on
the GPU in a window goes to the CPU, the 3D texture is released at once rather
than with `ReleaseGraphicsResources()`, and the image is uploaded again if a
prop comes back. A prop that goes to the CPU without having
been asked to says why in a warning, once for each reason.

## Not done yet

- The whole image, or with `Streaming` the part the pipeline delivered, is one
  texture. There is no bricking and no memory budget.
- The texture belongs to one mapper and one render window. Several mappers
  that show the same image, as the views of a multi-planar display do, each
  upload it.
- The hardware selector reads cell ids from an ordinary frame, in which an
  image that is not pickable still writes depth. It hides what is drawn after
  it and behind it from a cell selection. A point selection draws a frame of
  its own, which leaves such an image out.
- `vtkWebGPUImageSliceMapper` does not use this code, so the CPU fallback is
  still drawn as a textured quad.
- The slice is lit as if by a headlight when the property has a diffuse
  coefficient; the lights of the renderer are not used.
- A WebAssembly build skips the tests below. Neither this module nor
  `VTK::RenderingImage` enables its tests for the browser, and they have not
  been run in one.

## Tests

The tests in `Testing/Cxx` compare frames with what `vtkImageResliceToColors`
computes on the CPU for the same slice, pixel by pixel, rather than with
baseline images: a slice that is off by a fraction of a voxel still looks
right. The `VTK::RenderingImage` tests run on this mapper too, as
`VTK::RenderingImageCxx-WebGPU-*`.
