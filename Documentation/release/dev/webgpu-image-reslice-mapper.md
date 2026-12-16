# WebGPU: image slices are resliced on the GPU

`vtkImageResliceMapper` cuts a 3D image with an arbitrary plane and draws the
result. Until now it did the cutting on the CPU on every backend: each time the
plane or the camera moved it ran `vtkImageResliceToColors` and uploaded a new
2D texture. With the WebGPU backend the image is now uploaded once as a 3D
texture and the slice is computed in the fragment shader, so moving the slice,
the camera, the window and level or the lookup table only rewrites a small
uniform buffer.

The work is done by `vtkWebGPUImageResliceMapper`, in the new
`VTK::RenderingImageWebGPU` module. It overrides `vtkImageResliceMapper` through
the object factory, the same way `VTK::RenderingVolumeWebGPU` provides the
volume mapper:

```cmake
find_package(VTK REQUIRED COMPONENTS
  RenderingImage
  RenderingImageWebGPU
  RenderingWebGPU)
```

Code that creates a `vtkImageResliceMapper` does not change.

## What the GPU mapper does

The slice geometry still comes from `vtkImageResliceMapper`, so the slice
plane, `SliceFacesCamera`, `SliceAtFocalPoint`, `JumpToNearestSlice`, `Border`,
`Background` and the slab settings behave as before. On top of that the shader
implements:

- nearest, linear and cubic interpolation, with the kernel and the border
  handling of `vtkImageInterpolator`;
- slab minimum, maximum, mean and sum, with the trapezoid rule and the sample
  count the CPU mapper uses;
- window and level, lookup tables, and two, three and four component images,
  as `vtkImageMapper3D` colors them;
- opacity, backing color, clipping planes, the passes of `vtkImageStack`, and
  the checkerboard where `vtkImageResliceMapper` draws one;
- the ids `vtkHardwareSelector` reads.

Voxels are read with `textureLoad` and interpolated in the shader, in 32 bit
floating point. Integer images are stored in integer textures of the same
width, so 8 and 16 bit values are exact, no optional WebGPU feature is needed,
and a 16 bit volume takes two bytes per voxel on the device. Doubles and 64 bit
integers are converted to 32 bit floats. The shader interpolates the values and
maps them to colors in 32 bit floats too. Where those do not resolve the window
in steps of the output, as with 32 bit integers beyond 2^24 or doubles far from
zero under a narrow window, the mapper slices on the CPU.

With `Streaming` on, the mapper asks the pipeline for the part of the image the
slice needs, as the CPU mapper does, and uploads that part when the slice
moves. That also lets it slice an image larger than the 3D texture limit of
the device.

## Changes to `vtkImageResliceMapper`

- `vtkImageResliceMapper::New()` now goes through the object factory.
  `VTK::RenderingImage` is an implementable module. When no override is
  registered, which is the case for every application that does not link
  `VTK::RenderingImageWebGPU`, the class is the CPU mapper it always was.
- `UseGPUReslice` is new and on by default. It has no effect in the base class.
  Turn it off to make a GPU implementation slice on the CPU.
- `GetSlicePolygonPoints()` gives subclasses the polygon the slice cuts from
  the image.

## Changes to the renderer and the WebGPU selector

- `vtkRenderer::SetCurrentProp()` and `GetCurrentProp()` are new. A
  `vtkRenderPass` that goes through the props of a renderer names the prop it
  is about to render, and `vtkDefaultPass` does. A render pass of your own that
  calls the props itself should do the same.
- `vtkWebGPURenderer::GetCurrentPropId()` is new. It gives the mapper of a prop
  inside a `vtkImageStack`, an assembly or a `vtkLODProp3D` the id of the prop
  the renderer, or its render pass, is drawing, which is the prop a selection
  names.
- `vtkWebGPUHardwareSelector` returned point ids as cell ids when a selection
  of cells followed a selection of points with no frame in between. It now
  draws an ordinary frame first in that case.
- `vtkWebGPUPolyDataMapper::ReleaseGraphicsResources()` followed the pointer of
  every renderer the mapper had drawn in, and crashed when one of them had been
  destroyed first. It now keeps weak pointers to them.

## Porting

Nothing is deprecated. These points apply when `vtkWebGPUImageResliceMapper` is
the class behind `vtkImageResliceMapper::New()`:

| What | With the GPU mapper | What to do |
| --- | --- | --- |
| `GetClassName()` | Returns `vtkWebGPUImageResliceMapper`. | Use `IsA()` or `SafeDownCast()`. |
| `GetImageReslice()->GetOutput()` | The filter is configured for the current slice but not executed, so its output is not the slice on the screen. | Call `UpdateWholeExtent()` on the filter after a render, or call `UseGPUResliceOff()`. |
| `SetInterpolator()` with an interpolator other than `vtkImageInterpolator` | The mapper slices on the CPU and warns once. | Nothing. |
| `ImageSampleFactor`, `NumberOfThreads` | No effect. The image is always sampled once per screen pixel. | Nothing. |
| `ResampleToScreenPixels` off, as `AutoAdjustImageQuality` sets it during interaction | The image is still sampled once per screen pixel with the full kernel, where the CPU mapper reslices at the resolution of the image and stretches the colors over the screen. Cubic interpolation and lookup tables with few entries look sharper than on the CPU. | Nothing. |
| `ResampleToScreenPixels`, `SeparateWindowLevelOperation` | No effect on the sampling: the image is always sampled once per screen pixel and colored after the interpolation. They keep the rest of what they decide in the CPU mapper. With a slice that faces the camera, `ResampleToScreenPixels` on and `SeparateWindowLevelOperation` off, the background is as transparent as the image and the checkerboard of the property is drawn. Otherwise the background is opaque and there is no checkerboard. Without a lookup table, `SeparateWindowLevelOperation` also turns a window below zero into a threshold. | Nothing. |
| Pixel values | Computed in 32 bit instead of 64 bit floating point. | Compare with a tolerance. |
| Device memory | The image is also held in a 3D texture, while a prop of the window draws it on the GPU. | Turn `Streaming` on for an image that does not fit. |

The mapper also slices on the CPU in the cases where the shader could not give
the same result as `vtkImageResliceToColors`:

- the lookup table uses a logarithmic scale or indexed lookup, does not fit a
  texture of the device, or is neither a `vtkLookupTable`, a
  `vtkWindowLevelLookupTable`, nor a `vtkColorTransferFunction` made of
  straight segments in RGB;
- the reslice filter is a subclass of `vtkImageResliceToColors`;
- the image has more than four components;
- 32 bit floats do not resolve the values within the window to a level of gray
  or an entry of the table, which happens to 32 bit integers beyond 2^24 and to
  doubles far from zero under a narrow window;
- the slab takes more than 4096 samples;
- the interpolator selects some of the components;
- the `vtkImageResliceToColors` filter was given a transform, reslice axes
  other than the identity, a stencil, a scalar shift, an output format other
  than RGBA, an output dimensionality other than 3, an information input, or
  the wrap, mirror or automatic cropping options;
- `Streaming` is on and the mapper is shared by several visible props or
  renderers.

`GetGPUResliceActive()` says which path the last render took.

When the object is created under another backend, for instance in an
application that links both OpenGL and WebGPU and renders with OpenGL, it
behaves exactly as `vtkImageResliceMapper`.

## Choosing a backend when both are linked

An application that links `VTK::RenderingOpenGL2` together with a module that
depends on `VTK::RenderingWebGPU`, such as this one or
`VTK::RenderingVolumeWebGPU`, should say which backend it wants with
`vtkObjectFactory::SetPreferences("RenderingBackend=OpenGL")`, the
`VTK_FACTORY_PREFER` environment variable or `--vtk-factory-prefer`. Without a
preference the first factory to register wins, and a library that depends on
`VTK::RenderingWebGPU` registers the WebGPU factory when it is loaded, which
can be before the application registers OpenGL. The `VTK::RenderingImage` tests
now name their backend for this reason and are registered as
`VTK::RenderingImageCxx-OpenGL-*` and `VTK::RenderingImageCxx-WebGPU-*`.
