## Rubber band styles survive a window resized during a drag

The rubber band interactor styles (`vtkInteractorStyleRubberBand2D`,
`vtkInteractorStyleRubberBand3D`, `vtkInteractorStyleRubberBandPick`,
`vtkInteractorStyleRubberBandZoom`) and `vtkInteractorStyleDrawPolygon` save the
window's pixels when the button goes down and write them back while dragging. A window
resized in between, as an application lowering its resolution during interaction does,
had pixels read past the end of the saved ones, and could crash. The band is now not
drawn over a window of another size, and the release renders instead.
