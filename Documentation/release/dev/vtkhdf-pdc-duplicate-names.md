## VTKHDF: support duplicate block names in composite structures

For both Multiblock and PartitionedDataSetCollection VTKHDF assembly group nodes and leaves,
one can now specify the `Name` attribute, overriding the HDF5 group name to set `vtkCompositeDataSet::NAME()`.

This is used to set duplicate names at different locations in the assembly,
while keeping unique block entries in the `VTKHDF/` root group.
