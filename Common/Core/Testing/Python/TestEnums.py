"""Test enum support in VTK-Python

Created on Nov 13, 2014 by David Gobbi
"""

import sys
from vtkmodules.vtkCommonColor import vtkColorSeries
from vtkmodules.vtkCommonCore import (
    vtkEventDataAction,
    vtkEventDataForDevice,
    vtkTimePointUtility,
)
from vtkmodules.vtkCommonMisc import vtkErrorCode

try:
    import vtkmodules.vtkIOEnSight as ensight
except ImportError:
    ensight = None

try:
    import vtkmodules.vtkFiltersVerdict as verdict
except ImportError:
    verdict = None

from vtkmodules.test import Testing

class TestEnum(Testing.vtkTest):
    def testGlobalNamespaceEnum(self):
        """Check that an enum in the global namespace was wrapped.
        """
        # defined in vtkGenericEnSightReader.h
        if ensight is not None:
            self.assertEqual(ensight.SINGLE_PROCESS_MODE, 0)
            self.assertEqual(ensight.SPARSE_MODE, 1)
            self.assertEqual(type(ensight.SINGLE_PROCESS_MODE),
                             ensight.EnsightReaderCellIdMode)
            self.assertEqual(type(ensight.SPARSE_MODE),
                             ensight.EnsightReaderCellIdMode)

    def testClassNamespaceEnum(self):
        """Check that an enum in a class namespace was wrapped.
        """
        # defined in vtkColorSeries.h
        self.assertEqual(vtkColorSeries.SPECTRUM, 0)
        self.assertEqual(type(vtkColorSeries.SPECTRUM),
                         vtkColorSeries.ColorSchemes)
        # defined in vtkErrorCode.h
        self.assertEqual(vtkErrorCode.FirstVTKErrorCode, 20000)
        self.assertEqual(type(vtkErrorCode.FirstVTKErrorCode),
                         vtkErrorCode.ErrorIds)

    def testAnonymousEnum(self):
        """Check that anonymous enums are wrapped.
        """
        # defined in vtkTimePointUtility.h
        self.assertEqual(vtkTimePointUtility.ISO8601_DATETIME_MILLIS, 0)

    def testEnumClass(self):
        """Check that "enum class" members are wrapped.
        """
        # defined in vtkEventData.h
        val = vtkEventDataAction.Unknown
        self.assertEqual(val, -1)
        obj = vtkEventDataForDevice()
        self.assertEqual(obj.GetAction(), val)
        self.assertEqual(type(obj.GetAction()), vtkEventDataAction)

    def testEnumOverload(self):
        """Check that an enum member picks the overload for its enum type.
        """
        # vtkMeshQuality has SetTriangleQualityMeasure(QualityMeasureTypes)
        # and SetTriangleQualityMeasure(int)
        if verdict is None:
            self.skipTest("vtkFiltersVerdict not available")
        quality = verdict.vtkMeshQuality()
        measure = verdict.vtkMeshQuality.QualityMeasureTypes.ASPECT_RATIO
        quality.SetTriangleQualityMeasure(measure)
        self.assertEqual(quality.GetTriangleQualityMeasure(), measure)
        # what the getter returns can be set back
        quality.triangle_quality_measure = quality.triangle_quality_measure
        # a plain integer takes the int overload
        quality.SetTriangleQualityMeasure(int(measure))
        self.assertEqual(quality.GetTriangleQualityMeasure(), measure)

if __name__ == "__main__":
    Testing.main([(TestEnum, 'test')])
