#!/usr/bin/env python
"""The field grouping properties of a new vtkIOSSCellGridReader can be read: this
used to throw, for want of the database properties behind them."""

from vtkmodules.vtkIOIOSS import vtkIOSSCellGridReader
from vtkmodules.test import Testing


class TestIOSSCellGridReaderProperties(Testing.vtkTest):
    def testDefaults(self):
        # The IOSS library's, not vtkIOSSReader's: the coefficients of a field
        # (EQPS_1, EQPS_2, ...) are grouped.
        reader = vtkIOSSCellGridReader()
        self.assertTrue(reader.GetGroupNumericVectorFieldComponents())
        self.assertTrue(reader.GetGroupAlphabeticVectorFieldComponents())
        self.assertEqual(reader.GetFieldSuffixSeparator(), "_")

    def testSetAndGet(self):
        reader = vtkIOSSCellGridReader()
        reader.SetGroupNumericVectorFieldComponents(False)
        self.assertFalse(reader.GetGroupNumericVectorFieldComponents())
        reader.SetFieldSuffixSeparator("")
        self.assertEqual(reader.GetFieldSuffixSeparator(), "")


if __name__ == "__main__":
    Testing.main([(TestIOSSCellGridReaderProperties, "test")])
