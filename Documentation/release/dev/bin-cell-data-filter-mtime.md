## vtkBinCellDataFilter re-executes when its bins change

`vtkBinCellDataFilter` did not include its bin values in its modified time, so
changing the bins with `SetValue()`, `SetNumberOfBins()` or `GenerateValues()`
after an update left the output binned the old way. It now does.
