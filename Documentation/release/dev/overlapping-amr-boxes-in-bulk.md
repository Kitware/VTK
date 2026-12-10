## Set and get every AMR box at once

`vtkOverlappingAMR` and `vtkOverlappingAMRMetaData` now have `SetAMRBoxes` and
`GetAMRBoxes`, which set or get the `vtkAMRBox` of every block in one call: an
integer array of 6 components, each block's low corner then its high corner,
blocks in the order of their absolute index. From Python, a NumPy array of shape
`(n, 6)` goes in, and comes out, without a copy, so a reader or writer can build
or read a hierarchy of thousands of blocks without a call per block.
