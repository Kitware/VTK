## WebGPU: a volume mapper whose picture other code renders

`vtkWebGPUExternalVolumeMapper`, in `VTK::RenderingVolumeWebGPU`, is a volume mapper
whose picture code outside VTK renders, on whatever device it likes, and which VTK
blends into the frame. It lets a library volume render its own data structures
(octrees, AMR, unstructured meshes) in a VTK scene without converting them to
`vtkImageData`. During its render, the mapper reads the depth the opaque geometry left
(`GetDepth()`, `GetDepthSize()`) and invokes `RenderEvent`; the observer renders the
volume as `GetCurrentRenderer()`'s camera sees it and hands back premultiplied RGBA
with `SetImage()`, of any size (it is stretched over the viewport, so a slow renderer
can draw smaller pictures while the camera moves). A C++ subclass can override
`RenderImage()` instead. `SetBounds()` gives the bounds of what is rendered when the
input's are not those. The volume is one finished layer over the opaque geometry, not
composited sample by sample with translucent geometry or other volumes.

In Python, subclass `vtkmodules.util.vtkWebGPUVolumeMapper.VTKPythonWebGPUVolumeMapperBase`
and override `RenderImage(renderer, volume)`.
