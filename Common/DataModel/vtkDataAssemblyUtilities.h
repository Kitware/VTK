// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkDataAssemblyUtilities
 * @brief collections of utilities for vtkDataAssembly
 *
 * vtkDataAssemblyUtilities provides useful utilities for working with
 * vtkDataAssembly.
 */

#ifndef vtkDataAssemblyUtilities_h
#define vtkDataAssemblyUtilities_h

#include "vtkCommonDataModelModule.h" // for export macros
#include "vtkObject.h"
#include "vtkSmartPointer.h" // for vtkSmartPointer

#include <string> // for std::string
#include <vector> // for std::vector

VTK_ABI_NAMESPACE_BEGIN
class vtkCompositeDataSet;
class vtkDataAssembly;
class vtkDataObject;
class vtkMultiBlockDataSet;
class vtkPartitionedDataSetCollection;
class vtkUniformGridAMR;

class VTKCOMMONDATAMODEL_EXPORT vtkDataAssemblyUtilities : public vtkObject
{
public:
  static vtkDataAssemblyUtilities* New();
  vtkTypeMacro(vtkDataAssemblyUtilities, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Returns the named used by VTK to correspond to a vtkDataAssembly
   * associated with the structure of a composite dataset.
   */
  static const char* HierarchyName() { return "Hierarchy"; }

  /**
   * String used as the attribute name for data assembly nodes to identify
   * data-assembly instances that represent a hierarchy.
   */
  static const char* CategoryHierarchyName() { return "vtk_category"; };

  /**
   * Value used for CategoryHierarchyName() attribute on the generate data assembly
   * when it represents the hierarchy for the input dataset.
   */
  static const char* CategoryHierarchy() { return "hierarchy"; };

  /**
   * Value used for CategoryHierarchyName() attribute on the generated data assembly
   * when the data assembly representation a hierarchy for the input with dataset indices
   * pointing to the transformed `vtkPartitionedDataSetCollection` rather than the input.
   */
  static const char* CategoryTransformedHierarchy() { return "xformed_hierarchy"; };

  /**
   * Convenience method to get a named vtkDataAssembly from a
   * vtkCompositeDataSet, if available. May return nullptr if none exists or
   * possible.
   */
  static vtkSmartPointer<vtkDataAssembly> GetDataAssembly(
    const char* name, vtkCompositeDataSet* cd);

  /**
   * Populates `hierarchy` with a representation of the hierarchy for the given
   * composite dataset `input`. A hierarchy represents the input dataset's
   * structure as represented in the dataset itself.
   *
   * If `output` is non-null, then the input is also
   * converted to a `vtkPartitionedDataSetCollection`. The vtkDataAssembly on
   * the `output` is updated to be a copy of the hierarchy with correct dataset
   * indices so that relationships in the input blocks are preserved.
   *
   * The generated hierarchy contains the needed attributes to convert output
   * back to the original vtkCompositeDataSet subclass using
   * `GenerateCompositeDataSetFromHierarchy`.
   *
   * When converting a `vtkMultiBlockDataSet`, the metadata of each leaf block
   * and multipiece goes to the output's metadata for its partitioned dataset
   * (`output->GetMetaData(index)`), and the metadata of each piece to its
   * partitioned dataset's metadata for the partition. A nested
   * `vtkMultiBlockDataSet` has no partitioned dataset, so the metadata of its
   * block is kept as text in attributes of its node in the hierarchy: a
   * non-empty name as the `label` attribute, and the other keys (an empty
   * name included) under `vtk_metadata`. Keys whose value is an object other
   * than a `vtkInformation` or a `vtkInformationVector`, and variants that
   * hold an object, are lost.
   *
   * The field data of the input and of each multipiece goes to the field data
   * of the output and of the partitioned dataset. The field data of a nested
   * `vtkMultiBlockDataSet` is kept in attributes of its node, under
   * `vtk_field.<index>`; each array comes back as the class that
   * `vtkAbstractArray::CreateArray` gives for its data type.
   *
   * A null leaf block becomes a partitioned dataset with one null partition,
   * so that the output has the same structure on all ranks whether the block
   * is null or not. An empty `vtkMultiPieceDataSet` becomes a partitioned
   * dataset without partitions.
   *
   * If input is not a `vtkMultiBlockDataSet`, `vtkPartitionedDataSetCollection`, or
   * `vtkUniformGridAMR`, then there's no hierarchy to represent and hence this
   * function will return `false`.
   *
   * @see HasCompatibilityHierarchy
   */
  static bool GenerateHierarchy(vtkCompositeDataSet* input, vtkDataAssembly* hierarchy,
    vtkPartitionedDataSetCollection* output = nullptr);

  ///@{
  /**
   * Inverse of `GenerateHierarchy`. Given a PDC (vtkPartitionedDataSetCollection) and
   * a vtkDataAssembly representing a target hierarchy, create a
   * appropriate vtkCompositeDataSet subclass representing that hierarchy.
   *
   * It should be used to convert an input PDC generated from `GenerateHierarchy`,
   * as it relies on some specific hierarchy attributes provided by this method.
   * So for now it can return the following types:
   * - vtkMultiBlockDataSet
   * - vtkUniformGridAMR
   *
   * For a vtkMultiBlockDataSet, the metadata and field data that
   * `GenerateHierarchy` moved to the PDC and its hierarchy are restored on
   * the blocks, multipieces and pieces.
   *
   * A note about vtkOverlappingAMR: since all meta-data necessary for
   * defining a valid vtkOverlappingAMR is not encoded in the hierarchy, the
   * return vtkOverlappingAMR is not complete (or valid) and is missing key
   * meta-data. Calling code must use other mechanisms to make the dataset
   * valid.
   *
   * @see HasCompatibilityHierarchy, GenerateHierarchy
   */
  static vtkSmartPointer<vtkCompositeDataSet> GenerateCompositeDataSetFromHierarchy(
    vtkPartitionedDataSetCollection* input, vtkDataAssembly* hierarchy);
  static vtkSmartPointer<vtkCompositeDataSet> GenerateCompositeDataSetFromHierarchy(
    vtkPartitionedDataSetCollection* input);
  ///@}

  ///@{
  /**
   * Return true if the PartitionedDataSetCollection has a hierarchy
   * that allows a conversion back to another vtkCompositeDataSet subclass,
   * as done in `GenerateCompositeDataSetFromHierarchy`.
   *
   * It expects some specific attributes as generated by `GenerateHierarchy`.
   * The hierarchy should have been generated from a vtkUniformGridAMR subclass
   * or from a vtkMultiBlockDataSet.
   */
  static bool HasCompatibilityHierarchy(vtkPartitionedDataSetCollection* input);
  static bool IsCompatibilityHierarchy(vtkDataAssembly* hierarchy);
  ///@}

  /**
   * Given a vtkDataAssembly and collection of selectors, returns a list of
   * selected composite indices for the selected nodes. The vtkDataAssembly can
   * represent either a hierarchy or simply be an assembly. For the later, an
   * associated `vtkPartitionedDataSetCollection` must be provided to correctly
   * determine the composite index for the selected nodes. When an
   * hierarchy is used, the hierarchy encodes enough information to determine
   * composite ids and hence the `data` argument must be nullptr.
   *
   * `leaf_nodes_only` can be used to indicate if the composite ids must only
   * refer to leaf nodes i.e. nodes that cannot have additional child nodes.
   */
  static std::vector<unsigned int> GetSelectedCompositeIds(
    const std::vector<std::string>& selectors, vtkDataAssembly* hierarchyOrAssembly,
    vtkPartitionedDataSetCollection* data = nullptr, bool leaf_nodes_only = false);

  ///@{
  /**
   * For a vtkDataAssembly representing an hierarchy, returns the selector for
   * the given composite id. Note, the selectors maybe best-match. When dealing
   * with vtkPartitionedDataSetCollection, for example, a composite id may point
   * to a particular dataset in a nested vtkPartitionedDataSet, however,
   * selectors are simply not expressive enough to pick a dataset at that level
   * and hence will simply point to the parent vtkPartitionedDataSet.
   */
  static std::string GetSelectorForCompositeId(unsigned int id, vtkDataAssembly* hierarchy);
  static std::vector<std::string> GetSelectorsForCompositeIds(
    const std::vector<unsigned int>& ids, vtkDataAssembly* hierarchy);
  static std::vector<std::string> GetSelectorsForCompositeIds(
    const std::vector<unsigned int>& ids, vtkDataAssembly* hierarchy, vtkDataAssembly* assembly);
  static std::vector<unsigned int> GetSelectorsCompositeIdsForCompositeIds(
    const std::vector<unsigned int>& ids, vtkDataAssembly* hierarchy);
  ///@}

protected:
  vtkDataAssemblyUtilities();
  ~vtkDataAssemblyUtilities() override;

  static bool GenerateHierarchyInternal(
    vtkUniformGridAMR* input, vtkDataAssembly* hierarchy, vtkPartitionedDataSetCollection* output);
  static bool GenerateHierarchyInternal(vtkMultiBlockDataSet* input, vtkDataAssembly* hierarchy,
    vtkPartitionedDataSetCollection* output);
  static bool GenerateHierarchyInternal(vtkPartitionedDataSetCollection* input,
    vtkDataAssembly* hierarchy, vtkPartitionedDataSetCollection* output);

private:
  vtkDataAssemblyUtilities(const vtkDataAssemblyUtilities&) = delete;
  void operator=(const vtkDataAssemblyUtilities&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
