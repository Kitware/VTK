#!/usr/bin/env python
"""A new vtkIOSSCellGridReader has vtkIOSSReader's field grouping defaults:
reading them does not throw for want of the database properties behind them."""

from vtkmodules.vtkIOIOSS import vtkIOSSCellGridReader, vtkIOSSReader
from vtkmodules.test import Testing


class TestIOSSCellGridReaderProperties(Testing.vtkTest):
    def testDefaults(self):
        reader = vtkIOSSCellGridReader()
        base = vtkIOSSReader()
        for name in ("GroupNumericVectorFieldComponents", "GroupAlphabeticVectorFieldComponents",
                     "FieldSuffixSeparator"):
            self.assertEqual(getattr(reader, "Get" + name)(), getattr(base, "Get" + name)(), name)

    def testSetAndGet(self):
        reader = vtkIOSSCellGridReader()
        reader.SetGroupNumericVectorFieldComponents(True)
        self.assertTrue(reader.GetGroupNumericVectorFieldComponents())
        reader.SetFieldSuffixSeparator("_")
        self.assertEqual(reader.GetFieldSuffixSeparator(), "_")


if __name__ == "__main__":
    Testing.main([(TestIOSSCellGridReaderProperties, "test")])
