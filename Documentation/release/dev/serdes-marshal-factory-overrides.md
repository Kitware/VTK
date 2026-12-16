# Serialize object factory overrides of marshalled classes

VTK now serializes `vtkOpenGLTextMapper`, `vtkWebGPUContextActor` and
`vtkOpenGLAvatar`. These classes override `vtkTextMapper`, `vtkContextActor`
and `vtkAvatar` through the object factory, so `New()` returns them in OpenGL
and WebGPU builds. Previously, the serializer could not find a handler for
the overriding type and failed to serialize text mappers, context actors and
avatars in VTK.wasm.
