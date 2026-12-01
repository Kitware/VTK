// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkLocatorRepresentationFilter
 * @brief   Generate a polygonal model of the levels of a spatial search object (a vtkLocator)
 *
 * vtkLocatorRepresentationFilter generates a polygonal representation of a spatial
 * search object (vtkLocator). The representation depends on the locator: for
 * vtkOBBTree it is a collection of oriented bounding boxes. The input is a
 * dataset of any type, and the output is a vtkPartitionedDataSetCollection
 * of vtkPolyData. You must also set the locator to use.
 *
 * Spatial search objects are generally used for collision detection and other
 * geometric operations. This filter generates one or more levels of the search
 * tree as a geometric approximation of the input, a form of data
 * simplification, or as a debugging and visualization aid for a locator.
 *
 * The output has one entry for each level requested with AddLevel(), in
 * increasing order, each holding one vtkPolyData. The level 0 is the root, and
 * a level that is deeper than the tree (greater than GetMaximumLevel()) is
 * skipped. If GenerateLeaves is on (it is off by default), a last entry
 * holds all the leaves of the locator, which may be at different levels. The
 * assembly of the output (root node "Root") has a node "LevelN" for each level N and a node
 * "Leaves" for the leaves, each with the index of its entry.
 *
 * @sa
 * vtkLocator vtkPointLocator vtkCellLocator vtkOBBTree
 */

#ifndef vtkLocatorRepresentationFilter_h
#define vtkLocatorRepresentationFilter_h

#include "vtkFiltersGeneralModule.h" // For export macro
#include "vtkPartitionedDataSetCollectionAlgorithm.h"

#include <set> // For std::set

VTK_ABI_NAMESPACE_BEGIN
class vtkLocator;

class VTKFILTERSGENERAL_EXPORT vtkLocatorRepresentationFilter
  : public vtkPartitionedDataSetCollectionAlgorithm
{
public:
  static vtkLocatorRepresentationFilter* New();
  vtkTypeMacro(vtkLocatorRepresentationFilter, vtkPartitionedDataSetCollectionAlgorithm);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Set/Get the locator that generates the representation. Its data set is
   * set to the input of the filter.
   */
  virtual void SetLocator(vtkLocator* locator);
  vtkGetObjectMacro(Locator, vtkLocator);
  ///@}

  /**
   * Add a level to generate, from 0 (the root) on. A level is only generated
   * when it is requested, so for the levels 2, 4 and 7 call AddLevel(2),
   * AddLevel(4) and AddLevel(7).
   */
  void AddLevel(int level);

  /**
   * Remove all levels.
   */
  void RemoveAllLevels();

  ///@{
  /**
   * Turn on/off the generation of the leaves of the locator in a last
   * entry. Off by default.
   */
  vtkSetMacro(GenerateLeaves, bool);
  vtkGetMacro(GenerateLeaves, bool);
  vtkBooleanMacro(GenerateLeaves, bool);
  ///@}

  ///@{
  /**
   * Get the maximum level that the locator has. Set during the execution.
   */
  vtkGetMacro(MaximumLevel, int);
  ///@}

  /**
   * Return the modification time of the filter, the locator included.
   */
  vtkMTimeType GetMTime() override;

protected:
  vtkLocatorRepresentationFilter();
  ~vtkLocatorRepresentationFilter() override;

  int FillInputPortInformation(int port, vtkInformation* info) override;
  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;
  void ReportReferences(vtkGarbageCollector* collector) override;

private:
  vtkLocatorRepresentationFilter(const vtkLocatorRepresentationFilter&) = delete;
  void operator=(const vtkLocatorRepresentationFilter&) = delete;

  vtkLocator* Locator = nullptr;
  std::set<int> Levels;
  bool GenerateLeaves = false;
  int MaximumLevel = 0;
};

VTK_ABI_NAMESPACE_END
#endif
