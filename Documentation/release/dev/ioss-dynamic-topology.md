## vtkIOSSReader reads Exodus files with dynamic topology

`vtkIOSSReader` now reads Exodus files whose mesh changes over time (dynamic topology, DTIO). The
topology epochs can be stored as groups of a single file, as a series of files (`x.g`,
`x.g-s0002`, ...), or as a limited number of files that are reused (`x.g-A`, `x.g-B`, ...). The
files of a series are found from any of them, and the time steps of all the epochs are listed.

The output always has the element blocks of all the epochs, with empty partitions for the blocks
that do not exist at the requested time. The entity and field selections are the union across the
epochs.

Reading the groups of a single file also works when IOSS splits the file across the ranks of a
parallel run.

The Exodus library bundled with VTK was built without its group support when used with the bundled
netCDF, because `netcdf_meta.h` was not included. It is now, so groups in Exodus files can be read.
