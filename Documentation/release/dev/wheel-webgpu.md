# WebGPU rendering in the Python wheels

VTK's Python wheels now include the WebGPU rendering backend. Installing `vtk`
also installs `vtkdawn-binaries`, a package containing the WebGPU library from
Google's [Dawn](https://dawn.googlesource.com/dawn), and VTK's Python modules use
that library unless `VTK_WEBGPU_LIBRARY` is set.

To prefer WebGPU while OpenGL is still the default backend, use the factory
preference environment variable before starting Python:

```sh
export VTK_FACTORY_PREFER="RenderingBackend=WebGPU,OpenGL"
```

Or set the same preferences from your application, before creating any VTK
objects:

```python
from vtkmodules.vtkCommonCore import vtkObjectFactory

vtkObjectFactory.SetPreferences("RenderingBackend=WebGPU,OpenGL")
```

## WebGPU needs macOS 12 or newer

`vtkdawn-binaries` needs macOS 12 or newer, so it is not installed on macOS 10.15
and 11. VTK itself still installs on those versions, but then the OpenGL backend
must be used.
