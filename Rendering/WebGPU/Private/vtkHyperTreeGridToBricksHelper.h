// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkHyperTreeGridToBricksHelper_h
#define vtkHyperTreeGridToBricksHelper_h

#include "vtkAMRToBricksHelper.h"
#include "vtkObject.h"
#include <vector>

#include "vtkSMPThreadLocal.h"

VTK_ABI_NAMESPACE_BEGIN

class vtkHyperTreeGrid;
class vtkHyperTreeGridNonOrientedGeometryCursor;
class vtkDataArray;

/**
 * @class vtkHyperTreeGridToBricksHelper
 * @brief HTG front-end of vtkAMRToBricksHelper (Wald et al. 2021): collects
 *        leaf cells (masked cells are skipped, optional interface arrays are
 *        read) and groups them into bricks via a k-d tree (§3.1.2).
 *        ABR/BVH stages live in the base class.
 */
class vtkHyperTreeGridToBricksHelper : public vtkAMRToBricksHelper
{
public:
  static vtkHyperTreeGridToBricksHelper* New();
  vtkTypeMacro(vtkHyperTreeGridToBricksHelper, vtkAMRToBricksHelper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  virtual void SetHyperTreeGrid(vtkHyperTreeGrid* htg);
  vtkHyperTreeGrid* GetHyperTreeGrid() const { return this->HyperTreeGrid; }

protected:
  vtkHyperTreeGridToBricksHelper();
  ~vtkHyperTreeGridToBricksHelper() override = default;

  // vtkAMRToBricksHelper interface
  void CollectInput() override;
  void BuildBricksFromInput() override;
  const char* GetInputTypeName() const override { return "HTG"; }

private:
  vtkHyperTreeGridToBricksHelper(const vtkHyperTreeGridToBricksHelper&) = delete;
  void operator=(const vtkHyperTreeGridToBricksHelper&) = delete;

  // Cell collected during the octree traversal. Bounds are float (they are
  // stored as float in the GPU brick struct anyway); interface data lives in
  // a separate parallel array to keep this record small for large HTGs.
  struct CollectedCell
  {
    float Bounds[6]; // World-space bounds
    unsigned int Level;
    float Scalar;
  };

  // Per-thread cell buffer (parallel traversal).
  struct ThreadLocalCells
  {
    std::vector<CollectedCell> Cells;
    std::vector<float> Interface; // 6 floats per cell, only when emitting interface data
    unsigned int MaxLevel = 0;
  };

  // Per-thread k-d tree output.
  struct ThreadLocalBricks
  {
    std::vector<vtkExaBrick> Bricks;
    std::vector<float> Scalars;
    std::vector<float> InterfaceData;
    // for ABR construction
    std::vector<float> BrickScalarMin;
    std::vector<float> BrickScalarMax;

    std::vector<char> OccupancyBuffer;
    unsigned int MaxLevel = 0;
  };

  ///@{
  /**
   *  Flatten the octree to finest cells per region, paper §3.1.
   */
  void CollectCells(std::vector<CollectedCell>& cells);
  void CollectCellsRecursive(vtkHyperTreeGridNonOrientedGeometryCursor* cursor,
    vtkDataArray* scalars, vtkDataArray* interfaceNormals, vtkDataArray* interfaceIntercepts,
    std::vector<CollectedCell>& cells, std::vector<float>& interface, unsigned int& maxLevel);
  ///}

  ///@{
  // k-d tree brick building, paper §3.1.2 (see base class).
  void BuildBricksKDTree(
    std::vector<CollectedCell>& cells, size_t start, size_t end, ThreadLocalBricks& tls);
  bool TryCreateBrick(const std::vector<CollectedCell>& cells, size_t start, size_t end,
    const double boxMin[3], const double boxMax[3], ThreadLocalBricks& tls);
  ///}

  vtkHyperTreeGrid* HyperTreeGrid;
  std::vector<CollectedCell> Cells;
  std::vector<float> CollectedInterface; // 6 floats per cell, only when EmitInterfaceData
  bool EmitInterfaceData = false;

  // Maximum number of same-level cells processed per parallel k-d tree chunk.
  static constexpr size_t MAX_CELLS_PER_KD_CHUNK = 500000;
};

VTK_ABI_NAMESPACE_END

#endif
