## Choose a software adapter for WebGPU

`vtkWebGPUConfiguration` has a `ForceFallbackAdapter` option that requests the WebGPU
implementation's fallback adapter, a software rasterizer, instead of a GPU. With Dawn this is
SwiftShader, on the Vulkan backend, so WebGPU rendering works on machines without a GPU:

```cpp
vtkNew<vtkWebGPUConfiguration> config;
config->SetBackend(vtkWebGPUConfiguration::BackendType::Vulkan);
config->ForceFallbackAdapterOn();
renderWindow->SetWGPUConfiguration(config);
```

Two environment variables set the defaults of a new `vtkWebGPUConfiguration`, so an application
or a test can choose its adapter without code changes: `VTK_WEBGPU_BACKEND` (a backend's name,
such as `vulkan` or `d3d12`) and `VTK_WEBGPU_FORCE_FALLBACK_ADAPTER` (`1`, `on`, `true` or `yes`
to turn it on; `0`, `off`, `false` or `no` to turn it off). A value that neither variable
recognizes warns and keeps the default. For example,
`VTK_WEBGPU_BACKEND=vulkan VTK_WEBGPU_FORCE_FALLBACK_ADAPTER=1` runs the WebGPU tests on
SwiftShader.
