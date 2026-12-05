## Hardware selection through `vtkAnariPass`

A renderer that draws through `vtkAnariPass` now supports hardware selection.
`vtkRenderer::PickProp()`, `vtkPropPicker`, the area pickers and anything else
built on `vtkHardwareSelector` used to find nothing there: the selector asks
each prop to draw its ids, and the pass draws the ANARI frame instead.

The pass now answers a selection from the ANARI frame. It asks the device for
the object and primitive id channels and turns them into the buffers the
selector reads, which identify the prop, the block of a composite dataset and
the cell. The cell is the one of the VTK dataset, so a quad that ANARI draws as
two triangles is selected as one cell. The arrays named with
`vtkPolyDataMapper::SetCellIdArrayName()` and `SetCompositeIdArrayName()` are
applied as they are with the OpenGL mappers.

`vtkHardwareSelector` gains `RegisterProps()` and `CapturePass()` for this. A
render pass that draws the buffer of a selection pass for all props at once
calls them in place of `Render()`.

Some limits remain:

* The device has to support the `ANARI_KHR_FRAME_CHANNEL_OBJECT_ID` and
  `ANARI_KHR_FRAME_CHANNEL_PRIMITIVE_ID` extensions. Without them a selection
  is empty, and a warning says so once.
* Points are not identified, so a selection of points is empty.
* A volume is selected as a prop, without a cell.
* A prop that is not pickable still hides the props behind it, because it
  stays in the ANARI scene.
* Once a selection has run, the frame keeps rendering the id channels.
* `vtkAnariRenderWindow` does not support hardware selection yet.
