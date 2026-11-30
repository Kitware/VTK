## Write vtkPartitionedDataSetCollection in writers

These writers handled only a `vtkMultiBlockDataSet` and now handle a
`vtkPartitionedDataSetCollection` too:

| Class | Change |
| --- | --- |
| `vtkXdmfWriter` | Writes the names of the entries of any tree |
| `vtkXdmf3Writer` | Writes any tree, where a `vtkPartitionedDataSetCollection` wrote nothing |
| `vtkGLTFWriter` | Each building can be any composite dataset of polydata |
| `vtkCesium3DTilesWriter` | Each building, and the mesh, can be any composite dataset of polydata |
| `vtkExodusIIWriter` | The entries under the "Side Sets" and "Node Sets" nodes of the assembly (`SideSets` and `NodeSets` once converted from a `vtkMultiBlockDataSet`) are written as side and node sets, not as element blocks |

Other changes in these writers:

- `vtkXdmfWriter` writes the names of the blocks after a nested `vtkMultiBlockDataSet`, which it
  took from the wrong blocks, and writes an AMR as one spatial collection per level instead of a
  flat list of its grids.
- `vtkXdmf3Writer` writes the pieces of a `vtkMultiPieceDataSet`, which it dropped, and the names
  of nested blocks.
- `vtkGLTFWriter` skips a top-level block that is not a composite dataset instead of crashing.
- `vtkGLTFWriter::WriteToStreamMultiBlock()` is deprecated for `WriteToStreamTree()`.
- `vtkCesium3DTilesWriter` gathers the buildings of a tile in a `vtkPartitionedDataSetCollection`
  instead of a `vtkMultiBlockDataSet`.
