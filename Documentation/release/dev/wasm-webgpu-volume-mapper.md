## VTK.wasm renders volumes with WebGPU

VTK.wasm now includes `vtkWebGPUVolumeRayCastMapper`. When the WebGPU backend is
preferred, `vtkGPUVolumeRayCastMapper` creates it, so volumes render in a WebGPU render
window and its WebGPU settings, such as adaptive sampling and empty space skipping, can be
set from JavaScript. Before, VTK.wasm created the OpenGL mapper, which cannot draw into a
WebGPU render window.
