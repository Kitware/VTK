## Prepare multiblock classes for vtkPartitionedDataSetCollection

### Deprecate classes that have a replacement

These classes output a `vtkMultiBlockDataSet` and already have a replacement that works with
`vtkPartitionedDataSetCollection`, so they are deprecated:

| Deprecated | Replacement |
| --- | --- |
| `vtkMultiBlockDataGroupFilter` | `vtkGroupDataSetsFilter`, with `SetOutputTypeToMultiBlockDataSet()` for a `vtkMultiBlockDataSet` output |
| `vtkSplitByCellScalarFilter` | `vtkExplodeDataSet` |
| `vtkAMRToMultiBlockFilter` | `vtkConvertToPartitionedDataSetCollection` |
| `vtkExtractLevel` | `vtkExtractBlockUsingDataAssembly` with one `/Root/LevelN` selector per level |
| `vtkExtractDataSets` | `vtkExtractBlockUsingDataAssembly` with `/Root/LevelN` selectors, which extracts whole levels |
| `vtkOCCTReader` | `vtkOCCTPDCReader` |
| `vtkReflectionFilter` | `vtkAxisAlignedReflectionFilter`, which keeps the input type instead of producing a `vtkUnstructuredGrid` |
| `vtkPReflectionFilter` | `vtkPAxisAlignedReflectionFilter` |
| `vtkQuadRotationalExtrusionFilter` | `vtkRotationalExtrusionFilter` with `GenerateQuads` on, and `AddAngleSelector()` instead of `AddPerBlockAngle()` |
| `vtkCPExodusIIInSituReader` | `vtkIOSSReader`; the zero-copy layout it was written for is gone since `vtkCPExodusIIElementBlock` was deprecated in 9.7 |
| `vtkEnSightMasterServerReader` | `vtkEnSightSOSGoldReader`, which reads every server of an EnSight Gold SOS file instead of one piece per reader |

The replacements output a `vtkPartitionedDataSetCollection`, except `vtkGroupDataSetsFilter` when
asked for a `vtkMultiBlockDataSet`. The AMR extractors become one partitioned dataset per level.

To move from `vtkReflectionFilter` to `vtkAxisAlignedReflectionFilter`:

| `vtkReflectionFilter` | `vtkAxisAlignedReflectionFilter` |
| --- | --- |
| `SetPlaneToXMin()`, `SetPlaneToYMin()`, `SetPlaneToZMin()` | `SetPlaneModeToXMin()`, `SetPlaneModeToYMin()`, `SetPlaneModeToZMin()` |
| `SetPlaneToXMax()`, `SetPlaneToYMax()`, `SetPlaneToZMax()` | `SetPlaneModeToXMax()`, `SetPlaneModeToYMax()`, `SetPlaneModeToZMax()` |
| `SetPlaneToX()`, `SetPlaneToY()`, `SetPlaneToZ()` and `SetCenter(c)` | `SetPlaneModeToPlane()` and a `vtkPlane` set with `SetReflectionPlane()`, with its normal along the axis and its origin at `c` on that axis |
| `SetPlane()`, `GetPlane()` with `USE_X_MIN` to `USE_Z` | `SetPlaneMode()`, `GetPlaneMode()` with `X_MIN` to `Z_MAX` and `PLANE` (the values differ) |
| `CopyInput` | `CopyInput` |
| `FlipAllInputArrays` | `ReflectAllInputArrays` |

`vtkHierarchicalDataExtractLevel` and `vtkHierarchicalDataExtractDataSets`, deprecated in 9.7, now
point to `vtkExtractBlockUsingDataAssembly` too.

`vtkRotationalExtrusionFilter` now sweeps each block of a composite input, and its output keeps the
type and structure of the input. `AddAngleSelector()` gives the blocks that a selector matches their
own angle; selectors use the data assembly of a `vtkPartitionedDataSetCollection` and the hierarchy
of a `vtkMultiBlockDataSet`. `GenerateQuads` builds the skirt from quads instead of triangle strips.
A full sweep in surfacic mode no longer gives cells that use points past the end of the output.

`vtkExtractBlockUsingDataAssembly` now asks an AMR reader that loads blocks on demand, such as
`vtkXMLUniformGridAMRReader` or `vtkAMREnzoReader`, for only the blocks of the selected levels, as
`vtkExtractLevel` did.

### Deprecate unused classes

These classes are unused, so they are deprecated:

| Deprecated | Replacement |
| --- | --- |
| `vtkCompositeDataDisplayAttributesLegacy` | `vtkCompositeDataDisplayAttributes` (the legacy OpenGL classes that used it are gone) |
| `vtkMultiBlockMergeFilter` | `vtkAppendPartitionedDataSetCollection`, which appends `vtkPartitionedDataSetCollection` inputs entry by entry |
| `vtkSpatialRepresentationFilter` | `vtkLocatorRepresentationFilter`, a new filter (see below) |
| `vtkStreamingStatistics` | The statistics algorithm itself: pass its previous output model to `SetInputModel()`, and it aggregates the new data into that model |

### Add vtkLocatorRepresentationFilter

`vtkLocatorRepresentationFilter` generates a polygonal representation of the levels of a spatial search
object (`vtkLocator`) for its input dataset, such as the oriented bounding boxes of a `vtkOBBTree`.
It replaces `vtkSpatialRepresentationFilter` and has the same properties, except that
`SetSpatialRepresentation()` is `SetLocator()` and `ResetLevels()` is `RemoveAllLevels()`.

Its output is a `vtkPartitionedDataSetCollection`, not a `vtkMultiBlockDataSet` whose block ids are
the levels. It has one entry for each level added with `AddLevel()`, named `LevelN` in its assembly,
and, with `GenerateLeaves` on, a last entry named `Leaves` (it was the block `MaximumLevel + 1`).

### Let the pipeline iterate over composite inputs

`vtk3DLinearGridPlaneCutter` and `vtk3DLinearGridCrinkleExtractor` no longer iterate over composite
inputs themselves; `vtkCompositeDataPipeline` (the default pipeline of a filter) or a subclass does, so
the output keeps the type and structure of the input. A
`vtkPartitionedDataSetCollection` input now gives a `vtkPartitionedDataSetCollection` that keeps its
assembly, instead of a `vtkMultiBlockDataSet` whose entries were multipieces. A leaf that is not an
unstructured grid gives an empty output instead of none.
