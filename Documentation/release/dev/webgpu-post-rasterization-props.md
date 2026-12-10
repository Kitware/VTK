## WebGPU: post rasterization props are drawn before later renderers

`vtkWebGPURenderer` renders a renderer's post rasterization props (such as
`vtkWebGPUComputePointCloudMapper`'s points) before the renderers drawn after it, on
higher layers or later on the same one, rather than once every renderer has drawn, so
those renderers are no longer covered by them and the props read their own renderer's
depth. A prop recorded twice in a frame (an occlusion culler records it twice) is
rendered once.
