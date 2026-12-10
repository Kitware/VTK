## Fix the quadratic pyramid's face functions in vtkCellGrid

The 18-function quadratic pyramid basis (`HGRAD` `C` of order 2, `PyrC2Basis.h`
and `PyrC2Gradient.h`) scaled its four triangular-face functions by 27/9 rather
than 27/8: a constant named `EIGHT` held 9. Each face function reached only 8/9
at its face's centroid, so the basis was not nodal, did not reproduce the
functions its degrees of freedom describe, and gave wrong values and gradients
away from the corners, edges and base centre wherever a cell grid evaluated a
quadratic pyramid. With the constant corrected the basis is nodal at the
corners, edges' middles, base centre and face centroids, and these points are
now listed as its Lagrange points, so `vtkLagrangePoints` and the cell grid's
change of basis can use them.
