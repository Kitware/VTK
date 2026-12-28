## ViewsScivis: lasso selection and selections in volumes

`vtkScivisSelector::SelectPolygon()` selects inside a polygon of display
coordinates, and `vtkScivisView`'s `INTERACTION_MODE_LASSO` selects what is drawn
around. A volume representation converts selections and highlights the outer
surface of what is selected (`GetSelectionActor()`), and a surface representation
takes a selection of its input's ids.
