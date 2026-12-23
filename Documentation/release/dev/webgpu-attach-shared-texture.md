# Render into memory shared with another graphics API

`vtkWebGPURenderWindow::AttachSharedTexture()` makes the memory imported with a
`vtkWebGPUSharedTexture`, such as a macOS IOSurface or a DXGI shared handle, the
color attachment of the render window. Each render then draws straight into that
memory, with no copy:

```cpp
vtkWebGPUSharedTexture::RequestFeatures(renderWindow->GetWGPUConfiguration());
renderWindow->Initialize();
vtkNew<vtkWebGPUSharedTexture> shared;
shared->ImportIOSurface(renderWindow, ioSurface);
renderWindow->AttachSharedTexture(shared);
renderWindow->Render(); // ioSurface now holds the image
```

Attach another texture between two renders to let the other API keep reading the
previous image. Frames rendered with `SwapBuffers` off, as for hardware
selection, leave the shared memory alone.
