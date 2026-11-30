# CGNS reader supports ZonePointers

`vtkCGNSReader` now supports the `NumberOfZones` and `ZonePointers` arrays of
`BaseIterativeData_t`. These arrays list the zones that are valid at each time
step, which is how CGNS describes meshes whose topology changes over time
(remeshing, moving interfaces, ...). When they are present, only the zones
referenced for the requested time step are read and returned as blocks of the
base. Previously, all the zones of every time step were read and displayed
simultaneously.
