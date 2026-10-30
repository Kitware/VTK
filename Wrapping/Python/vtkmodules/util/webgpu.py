"""Use the WebGPU library in the `vtkdawn-binaries` package, if installed.

Imported when `vtkRenderingWebGPU` loads. This does not select the WebGPU
backend.
"""

import os

if not os.environ.get("VTK_WEBGPU_LIBRARY"):
    try:
        import vtkdawn_binaries
    except ImportError:
        pass
    else:
        os.environ["VTK_WEBGPU_LIBRARY"] = vtkdawn_binaries.get_library_path()
