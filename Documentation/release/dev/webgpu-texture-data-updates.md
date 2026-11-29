# WebGPU: texture data updates

Editing the image data of a `vtkTexture` in place and calling `Modified()` now updates the
texture in the WebGPU backend; before, the old image stayed on screen. When only the pixel
values change, the backend writes them into the existing GPU texture and keeps its view and
sampler, so actors do not rebuild their bind groups. A new texture is created only when the
size, format, mipmap levels or usage change, and the texture it replaces is now released
instead of leaking on every update.
