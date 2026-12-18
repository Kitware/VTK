"""Check that the installed VTK wheel can create a WebGPU device."""

import sys

from vtkmodules.vtkRenderingWebGPU import vtkWebGPUConfiguration

config = vtkWebGPUConfiguration()
if not config.Initialize():
    sys.exit("Could not create a WebGPU device")
print(f"WebGPU graphics API: {config.GetBackendInUseAsString()}")
