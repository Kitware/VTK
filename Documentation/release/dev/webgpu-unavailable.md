## WebGPU render windows without a WebGPU implementation

When the WebGPU implementation library cannot be loaded, a WebGPU render window
reports it once and does not render, instead of crashing. Reading its pixels gives
zeros with an error, and a hardware selection selects nothing.
