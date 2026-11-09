## vtkMultiBlockDataSet to vtkPartitionedDataSetCollection conversion keeps more

Converting a `vtkMultiBlockDataSet` to a `vtkPartitionedDataSetCollection` with `vtkConvertToPartitionedDataSetCollection`
and back with `vtkConvertToMultiBlockDataSet`, or with the `vtkDataAssemblyUtilities` functions they use, now keeps:

* every metadata key of a block, not only its name;
* the field data of the root and of every nested `vtkMultiBlockDataSet`;
* the field data and the block metadata of a `vtkMultiPieceDataSet`;
* the metadata of each `vtkMultiPieceDataSet` piece, stored as the metadata of the matching partition.

A nested `vtkMultiBlockDataSet` has no entry in the collection, only a node in its `vtkDataAssembly`, so its metadata and
field data are stored as text in attributes of that node. Since the collection now holds this data, files written from
it, such as `.vtpc` files, include it too. Every kind of
leaf survives the round trip, including `vtkHyperTreeGrid` and objects that are not a `vtkDataSet`, such as `vtkTable`,
along with null and empty blocks, nesting and pieces.

The composite ids of a `vtkMultiBlockDataSet`, which are the flat indices of its iterator, map to selectors of the
collection with `vtkDataAssemblyUtilities::GetSelectorsForCompositeIds`, and back with `GetSelectedCompositeIds`. A
selector built this way picks exactly the entries of the collection that hold the block, so block indices saved for a
`vtkMultiBlockDataSet` can be translated to selectors.

The text of a key's value comes from two new virtual methods of `vtkInformationKey`, `GetValueAsString` and
`SetValueFromString`. The keys of strings, numbers, variants, vectors of them and keys implement them, and a key class of
your own can override them to be kept too. `vtkInformationSerDesHelper` also uses them for key classes it does not know.

Two changes affect existing pipelines:

* A null block now becomes an entry with one null partition, as a null `vtkMultiPieceDataSet` piece already did, instead
  of an entry without partitions. The structure of the collection is then the same on all ranks of a distributed
  dataset, where a block is usually null on every rank but the one that holds it. Since each null block adds a
  partition, the flat indices of the converted collection after a null block are one higher than before. An empty
  `vtkMultiPieceDataSet` still gives an entry without partitions.
* `vtkPartitionedDataSet::RemoveNullPartitions` and the pruning of `vtkExtractBlock` no longer drop partitions that are
  not a `vtkDataSet`, such as a `vtkTable` or a `vtkHyperTreeGrid`, and `vtkDataObjectToConduit` skips null partitions
  instead of crashing on them.

Some limitations remain:

* On a nested `vtkMultiBlockDataSet`, metadata keys that hold an object other than a `vtkInformation` or a
  `vtkInformationVector`, and variants that hold an object, are lost, and each field data array comes back as the class
  that `vtkAbstractArray::CreateArray` gives for its data type (a `vtkIntArray` as a `vtkTypeInt32Array`, for example).
* A piece of a `vtkMultiPieceDataSet` cannot be selected on its own: its selector picks the whole multipiece.
* An empty block name is treated as no name.
