#!/usr/bin/env python
"""Every filter that keeps a list of contour values, labels or bin values sets
and gets the whole list at once: what is set reads back, setting the same list
again does not modify the filter, and a different list does."""

import importlib

from vtkmodules.test import Testing

# (module, class, property): the classes outside VTK::FiltersCore are checked
# when their module is built.
CLASSES = [
    ("vtkCommonMisc", "vtkContourValues", "contour_values"),
    ("vtkFiltersCore", "vtkContourFilter", "contour_values"),
    ("vtkFiltersCore", "vtkContour3DLinearGrid", "contour_values"),
    ("vtkFiltersCore", "vtkContourGrid", "contour_values"),
    ("vtkFiltersCore", "vtkCutter", "contour_values"),
    ("vtkFiltersCore", "vtkFlyingEdges2D", "contour_values"),
    ("vtkFiltersCore", "vtkFlyingEdges3D", "contour_values"),
    ("vtkFiltersCore", "vtkGridSynchronizedTemplates3D", "contour_values"),
    ("vtkFiltersCore", "vtkMarchingCubes", "contour_values"),
    ("vtkFiltersCore", "vtkMarchingSquares", "contour_values"),
    ("vtkFiltersCore", "vtkRectilinearSynchronizedTemplates", "contour_values"),
    ("vtkFiltersCore", "vtkSynchronizedTemplates2D", "contour_values"),
    ("vtkFiltersCore", "vtkSynchronizedTemplates3D", "contour_values"),
    ("vtkFiltersCore", "vtkSurfaceNets2D", "label_values"),
    ("vtkFiltersCore", "vtkSurfaceNets3D", "label_values"),
    ("vtkFiltersCore", "vtkBinCellDataFilter", "bin_values"),
    ("vtkFiltersAMR", "vtkAMRContourFilter", "contour_values"),
    ("vtkFiltersGeneral", "vtkDiscreteFlyingEdges2D", "contour_values"),
    ("vtkFiltersGeneral", "vtkDiscreteFlyingEdges3D", "contour_values"),
    ("vtkFiltersGeneral", "vtkDiscreteFlyingEdgesClipper2D", "contour_values"),
    ("vtkFiltersGeneral", "vtkImageMarchingCubes", "contour_values"),
    ("vtkFiltersGeneral", "vtkMarchingContourFilter", "contour_values"),
    ("vtkFiltersGeneric", "vtkGenericContourFilter", "contour_values"),
    ("vtkFiltersGeneric", "vtkGenericCutter", "contour_values"),
    ("vtkFiltersHyperTree", "vtkHyperTreeGridContour", "contour_values"),
    ("vtkFiltersMeshing", "vtkGeneralizedSurfaceNets3D", "label_values"),
    ("vtkFiltersMeshing", "vtkLabeledImagePointSampler", "label_values"),
    ("vtkFiltersModeling", "vtkBandedPolyDataContourFilter", "contour_values"),
    ("vtkFiltersOpenTURNS", "vtkOTDensityMap", "contour_values"),
]


class TestContourValuesList(Testing.vtkTest):
    def testListsReadBackAndModifyOnlyOnChange(self):
        checked, missing = [], []
        for module_name, class_name, prop in CLASSES:
            try:
                module = importlib.import_module("vtkmodules." + module_name)
            except ImportError:
                missing.append(class_name)
                continue
            obj = getattr(module, class_name)()
            values = [0.5, 1.25, -3.0]

            setattr(obj, prop, values)
            self.assertEqual(list(getattr(obj, prop)), values, class_name)

            before = obj.GetMTime()
            setattr(obj, prop, list(values))
            self.assertEqual(obj.GetMTime(), before,
                             f"{class_name}: setting the same {prop} modified it")

            setattr(obj, prop, [0.5, 1.25])
            self.assertGreater(obj.GetMTime(), before,
                               f"{class_name}: setting a shorter {prop} did not modify it")
            self.assertEqual(list(getattr(obj, prop)), [0.5, 1.25], class_name)

            before = obj.GetMTime()
            setattr(obj, prop, [0.5, 2.0])
            self.assertGreater(obj.GetMTime(), before,
                               f"{class_name}: changing a value of {prop} did not modify it")

            setattr(obj, prop, [])
            self.assertEqual(list(getattr(obj, prop)), [], class_name)
            checked.append(class_name)
        print(f"checked {len(checked)} classes; not built: {', '.join(missing) or 'none'}")
        self.assertGreaterEqual(len(checked), 16)


if __name__ == "__main__":
    Testing.main([(TestContourValuesList, "test")])
