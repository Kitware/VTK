## Handle both vtkPartitionedDataSetCollection and vtkMultiBlockDataSet

These classes handled only a `vtkMultiBlockDataSet` and now handle a
`vtkPartitionedDataSetCollection` too:

| Class | Change |
| --- | --- |
| `vtkComputeHistogram2DOutliers` | The histogram port takes the `vtkImageData` leaves of any tree |
| `vtkConvertSelectionDomain` | The domain map port takes the `vtkTable` leaves of any tree |
| `vtkGeometryFilterDispatcher` | Block colors go to the leaves of a nested tree, not to the tree as if it were a leaf |
| `vtkOTScatterPlotMatrix` | Draws the density maps of any composite output of `vtkOTDensityMap` |
| `vtkDataObjectGenerator` | A `PDC{}` program builds a collection: each data set in it is an entry with one partition, and each group an entry with one partition per data set, so `PDC{ ID1 (PD1 PD1) }` gives two entries, the second with two partitions |
| `vtkCommunicator` | `GatherV` gathers a `vtkPartitionedDataSet` or a `vtkPartitionedDataSetCollection`, as `Send` and `Receive` already did, instead of failing with "Cannot gather" |
| `vtkPLagrangianParticleTracker` | In parallel, composite surfaces other than a `vtkMultiBlockDataSet` stay a `vtkPartitionedDataSetCollection` instead of being rebuilt as a `vtkMultiBlockDataSet` |
| `render_window_serializer.py` | Serializes a `vtkPartitionedDataSet` or a `vtkPartitionedDataSetCollection` as merged polydata, like a `vtkMultiBlockDataSet` |

`vtkParallelCoordinatesHistogramRepresentation` works again with outliers: it connects the histograms
of `vtkPairwiseExtractHistogram2D`, a `vtkPartitionedDataSetCollection`, to
`vtkComputeHistogram2DOutliers`, which refused them.

`vtkPLagrangianParticleTracker::TmpSurfaceInputMB` is deprecated for `TmpSurfaceInputComposite`, which holds a
`vtkMultiBlockDataSet` or a `vtkPartitionedDataSetCollection`.
