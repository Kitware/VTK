## WebGPU hardware selection and picking

With the WebGPU backend, you can now change the visibility or pickability of a
block and call `vtkHardwareSelector::Select()` without first rendering the scene.
Both point and cell selection honor the per-cell composite IDs
specified with `vtkCompositePolyDataMapper::SetCompositeIdArrayName()`.

When picking points on a composite dataset, the surface occludes points behind
it without reporting hits between vertices. The pick footprint uses the larger
of the actor's point size and selection point size.

Calling `SwapBuffersOff()` on a WebGPU render window now skips the copy to the
surface and presentation. The rendered image is still available for readback.
