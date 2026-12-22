# WebGPU composite mapper redraws blocks whose points change

The WebGPU composite polydata mapper now redraws a block when its points move or are replaced by
another array. It previously kept the old geometry until the point data or the mapper changed.
