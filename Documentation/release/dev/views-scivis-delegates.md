## ViewsScivis: geometry and mapper delegates

`vtkSurfaceRepresentation` takes a geometry delegate (`SetGeometryDelegate()`, an
algorithm run on its input in place of `vtkGeometryFilterDispatcher`) and a mapper
delegate (`SetMapperDelegate()`, drawing in place of the composite mapper and following
the representation's coloring), so data the built-in stages do not take, such as a
Python data object of higher-order cells, can be drawn by stages of its own.
