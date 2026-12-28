"""Polygon faces with different numbers of points are not the same face.

vtkUnstructuredGridGeometryFilter removes the faces that two cells share. The end face
of a pentagonal prism and that of a hexagonal prism are both polygons. They can have
five points in common, in the same order, but neither covers the other, so both stay.
"""

from vtkmodules.test import Testing
from vtkmodules.vtkCommonCore import vtkPoints
from vtkmodules.vtkCommonDataModel import (
    VTK_HEXAGONAL_PRISM,
    VTK_PENTAGONAL_PRISM,
    vtkUnstructuredGrid,
)
from vtkmodules.vtkFiltersGeometry import vtkUnstructuredGridGeometryFilter

# The corners of a hexagon. The pentagon is the hexagon without the last one.
HEXAGON = [(2, 0), (1, 2), (-1, 2), (-2, 0), (-1, -2), (1, -2)]

# The prisms are on opposite sides of z = 0 and share points 0 to 4 there.
PENTAGONAL_PRISM = [0, 1, 2, 3, 4, 6, 7, 8, 9, 10]
HEXAGONAL_PRISM = [0, 5, 4, 3, 2, 1, 11, 16, 15, 14, 13, 12]


def count_faces(cells):
    points = vtkPoints()
    for x, y in HEXAGON:
        points.InsertNextPoint(x, y, 0)
    for x, y in HEXAGON[:5]:
        points.InsertNextPoint(x, y, 1)
    for x, y in HEXAGON:
        points.InsertNextPoint(x, y, -1)

    grid = vtkUnstructuredGrid()
    grid.SetPoints(points)
    for cell_type, ids in cells:
        grid.InsertNextCell(cell_type, len(ids), ids)

    surface = vtkUnstructuredGridGeometryFilter()
    surface.SetInputData(grid)
    surface.Update()
    return surface.GetOutput().GetNumberOfCells()


class TestPolygonFaces(Testing.vtkTest):
    def testDifferentNumberOfPoints(self):
        pentagonal = (VTK_PENTAGONAL_PRISM, PENTAGONAL_PRISM)
        hexagonal = (VTK_HEXAGONAL_PRISM, HEXAGONAL_PRISM)
        # 7 faces and 8 faces, none of them shared
        self.assertEqual(count_faces([pentagonal, hexagonal]), 15)
        self.assertEqual(count_faces([hexagonal, pentagonal]), 15)

    def testSharedFace(self):
        # The same prism twice, the second one turned over: the pentagon they share is removed
        other = [0, 4, 3, 2, 1, 11, 15, 14, 13, 12]
        cells = [(VTK_PENTAGONAL_PRISM, PENTAGONAL_PRISM), (VTK_PENTAGONAL_PRISM, other)]
        self.assertEqual(count_faces(cells), 12)


if __name__ == "__main__":
    Testing.main([(TestPolygonFaces, "test")])
