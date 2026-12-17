# Changelog

## VTKHDF - 2.10

- add an optional string `Name` attribute for composite assembly groups and leaf blocks

## VTKHDF - 2.9

- a polyhedron can use a face in reverse: `PolyhedronToFaces` lists face `n` as `-(n+1)` to traverse it the other way, so that two polyhedra can share one face

## VTKHDF - 2.8

- add specification for `Table`

## VTKHDF - 2.7

- add specification for `RectilinearGrid` and `StructuredGrid`

## VTKHDF - 2.6

- add specification for dataset attributes

## VTKHDF - 2.5

- add specification for Unstructured Grid polyhedrons

## VTKHDF - 2.4

- add specification for `HyperTreeGrid`

## VTKHDF - 2.3

- fix array names which miss the `s` to be consistent with other temporal dataset in case of the temporal `OverlappingAMR`. It concerns these data names: `NumberOfBox`, `AMRBoxOffset`, `Point/Cell/FieldDataOffset`.

## VTKHDF - 2.2

- add support for temporal `OverlappingAMR`
- add official support for ignored data outside of `VTKHDF`

## VTKHDF - 2.1

- add specification in the format for `PartitionedDataSetCollection` and `MultiBlockDataSet`

## VTKHDF - 2.0

- extends the specification for `PolyData`.

- add support for `Temporal` dataset for `PolyData`, `ImageData` and `UnstructuredGrid`.

## VTKHDF - 1.0

- add specification for these vtk data types:
  - `UnstructuredGrid`
  - `ImageData`
  - `Overlapping AMR`
