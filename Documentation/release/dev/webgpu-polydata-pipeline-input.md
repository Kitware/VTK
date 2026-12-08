## WebGPU polydata mappers follow changes to their input

The WebGPU polydata mapper now draws the current input when a renderer has no cullers.
Replacing the data or connecting a new source takes effect on the next render. Changes to an
upstream filter also reach the mapper without an explicit `Update()` call. A static mapper
continues to use the data its input already produced.
