## Conduit polyhedra share their faces and are oriented outward

`vtkConduitSource` stores each Blueprint `subelements` face of a polyhedral mesh once, without
a copy when the subelements use 32- or 64-bit indices, and orients the polyhedra outward.

`vtkPolyhedronCellArray::OrientFaces()` orients the faces of any polyhedra outward or inward.
The CGNS reader uses it for files whose NFACE_n or ParentElements do not orient the faces
outward.
