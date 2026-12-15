#!/usr/bin/env python
"""A reader is modified when one of its array selections changes, however the
change is made: through the reader's methods, the selection object or its
Python mapping."""

import gc

from vtkmodules.vtkIONetCDF import vtkNetCDFUGRIDReader
from vtkmodules.test import Testing


class TestUGRIDArraySelectionObserved(Testing.vtkTest):
    def testSettingChangesModify(self):
        reader = vtkNetCDFUGRIDReader()
        selection = reader.GetPointDataArraySelection()
        selection.AddArray("pressure")
        selection.AddArray("velocity", False)
        # Through the selection itself...
        before = reader.GetMTime()
        selection.DisableArray("pressure")
        self.assertGreater(reader.GetMTime(), before)
        # ...its Python mapping...
        before = reader.GetMTime()
        selection["velocity"] = True
        self.assertGreater(reader.GetMTime(), before)
        before = reader.GetMTime()
        selection["velocity"] = True
        self.assertEqual(reader.GetMTime(), before, "the same setting modified the reader")
        # ...and the reader's methods, for cell arrays too.
        reader.GetCellDataArraySelection().AddArray("material")
        before = reader.GetMTime()
        reader.SetCellArrayStatus("material", 0)
        self.assertGreater(reader.GetMTime(), before)
        before = reader.GetMTime()
        reader.SetCellArrayStatus("material", 0)
        reader.SetPointArrayStatus("velocity", 1)
        self.assertEqual(reader.GetMTime(), before, "the same status modified the reader")

    def testASelectionOutlivingItsReader(self):
        reader = vtkNetCDFUGRIDReader()
        selection = reader.GetPointDataArraySelection()
        selection.AddArray("pressure")
        del reader
        gc.collect()
        selection.DisableArray("pressure")  # must not reach the deleted reader
        self.assertFalse(selection.ArrayIsEnabled("pressure"))


if __name__ == "__main__":
    Testing.main([(TestUGRIDArraySelectionObserved, "test")])
