## Output vtkPartitionedDataSetCollection instead of vtkMultiBlockDataSet

These classes now output a `vtkPartitionedDataSetCollection` where they output a
`vtkMultiBlockDataSet`:

| Class | Change |
| --- | --- |
| `vtkDistributedDataFilter` | A composite input other than a `vtkMultiBlockDataSet` gives a `vtkPartitionedDataSetCollection`: a `vtkPartitionedDataSetCollection` keeps its assembly, and a `vtkPartitionedDataSet` becomes its only entry. In parallel, each entry gets the largest number of partitions across ranks |
| `vtkAnnotationLink` | The domain maps of output port 1, one entry per map |
| `vtkProbeLineFilter` | With `AggregateAsPolyData` off, one entry per probed line |
| `vtkTemporalFractal` | With `GenerateRectilinearGrids` on, one entry per grid, grouped by level under the `LevelN` nodes of its assembly |
| `vtkCompositeDataPipeline` | A filter that does not output `vtkUniformGrid`, run on each block of an AMR input, gives a collection with the structure of the AMR |
