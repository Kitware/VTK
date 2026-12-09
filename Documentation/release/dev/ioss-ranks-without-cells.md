## vtkIOSSReader no longer hangs when a rank has no cells of a block

When IOSS splits a single Exodus file across the ranks of a parallel run, a block can have no cells
on some of the ranks, for example when a small block comes first and the first rank owns all of it.
Those ranks used to skip the collective reads that the other ranks were waiting for, so opening such
a file hung (paraview/paraview#23475). They now take part in all the reads, and then give no
partition for the block. Merging the element blocks (`MergeExodusEntityBlocks`) works on these ranks
as well.
