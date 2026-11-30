// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkHyperTreeGridToBricksHelper.h"

#include "vtkCellData.h"
#include "vtkDataArray.h"
#include "vtkHyperTreeGrid.h"
#include "vtkHyperTreeGridNonOrientedGeometryCursor.h"
#include "vtkObjectFactory.h"
#include "vtkSMPThreadLocal.h"
#include "vtkSMPTools.h"
#include "vtkSmartPointer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>
#include <utility>

namespace
{
// Absolute geometric epsilon: cell widths below this are treated as
// degenerate (avoids division by ~zero when computing grid indices).
constexpr double CELL_SIZE_EPSILON = 1e-12;
}

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkHyperTreeGridToBricksHelper);

//------------------------------------------------------------------------------
vtkHyperTreeGridToBricksHelper::vtkHyperTreeGridToBricksHelper()
{
  this->HyperTreeGrid = nullptr;
  this->BricksData.MaxLevel = 0;
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::SetHyperTreeGrid(vtkHyperTreeGrid* htg)
{
  if (this->HyperTreeGrid != htg)
  {
    this->HyperTreeGrid = htg;
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::CollectInput()
{
  if (!this->HyperTreeGrid)
  {
    vtkWarningMacro("Cannot BuildBricks: HyperTreeGrid is not set.");
    return;
  }

  // Stage 1: Collect all leaf cells from the HTG (Section 3.1)
  this->Cells.clear();
  this->CollectCells(this->Cells);
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::BuildBricksFromInput()
{
  if (this->Cells.empty())
  {
    return;
  }

  // Pre-sort by level so same-level cells are contiguous. Levels are
  // small non-negative integers, so counting sort is O(n+maxLevel).
  // The permutation is applied to BOTH Cells and CollectedInterface so the
  // per-cell interface data stays aligned with its cell.
  {
    const size_t n = this->Cells.size();
    std::vector<size_t> perm(n);
    std::vector<size_t> levelStart(this->BricksData.MaxLevel + 2, 0);
    for (const auto& c : this->Cells)
    {
      levelStart[c.Level + 1]++;
    }
    for (unsigned int l = 0; l <= this->BricksData.MaxLevel; ++l)
    {
      levelStart[l + 1] += levelStart[l];
    }
    std::vector<size_t> cursor(levelStart.begin(), levelStart.end() - 1);
    for (size_t i = 0; i < n; ++i)
    {
      perm[cursor[this->Cells[i].Level]++] = i;
    }
    std::vector<CollectedCell> sorted;
    sorted.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
      sorted.push_back(this->Cells[perm[i]]);
    }
    this->Cells = std::move(sorted);
    if (this->EmitInterfaceData)
    {
      std::vector<float> sortedIface;
      sortedIface.reserve(this->CollectedInterface.size());
      for (size_t i = 0; i < n; ++i)
      {
        const size_t src = perm[i] * 6;
        sortedIface.insert(sortedIface.end(), this->CollectedInterface.begin() + src,
          this->CollectedInterface.begin() + src + 6);
      }
      this->CollectedInterface = std::move(sortedIface);
    }
  }

  // Chunks never straddle a level boundary, so the k-d tree always sees
  // same-level cells.
  struct Chunk
  {
    size_t start, end;
  };
  std::vector<Chunk> chunks;
  chunks.reserve(this->Cells.size() / MAX_CELLS_PER_KD_CHUNK);
  {
    size_t rangeStart = 0;
    for (size_t i = 1; i <= this->Cells.size(); ++i)
    {
      if (i == this->Cells.size() || this->Cells[i].Level != this->Cells[rangeStart].Level)
      {
        for (size_t s = rangeStart; s < i; s += MAX_CELLS_PER_KD_CHUNK)
        {
          chunks.push_back({ s, std::min(s + MAX_CELLS_PER_KD_CHUNK, i) });
        }
        rangeStart = i;
      }
    }
  }

  // Process chunks in parallel with thread-local output buffers
  vtkSMPThreadLocal<ThreadLocalBricks> tlsBricks;
  vtkSMPTools::For(0, chunks.size(),
    [&](size_t start, size_t end)
    {
      auto& local = tlsBricks.Local();
      for (size_t i = start; i < end; ++i)
      {
        this->BuildBricksKDTree(this->Cells, chunks[i].start, chunks[i].end, local);
      }
    });

  // Merge thread-local output, rebasing ScalarOffset/InterfaceOffset.
  size_t scalarBase = 0;
  size_t ifaceBase = 0;
  for (auto it = tlsBricks.begin(); it != tlsBricks.end(); ++it)
  {
    for (auto& brick : it->Bricks)
    {
      brick.ScalarOffset += static_cast<unsigned int>(scalarBase);
      brick.InterfaceOffset += static_cast<unsigned int>(ifaceBase);
    }
    this->BricksData.Scalars.insert(
      this->BricksData.Scalars.end(), it->Scalars.begin(), it->Scalars.end());
    scalarBase += it->Scalars.size();
    this->BricksData.InterfaceData.insert(
      this->BricksData.InterfaceData.end(), it->InterfaceData.begin(), it->InterfaceData.end());
    ifaceBase += it->InterfaceData.size();
    this->BricksData.Bricks.insert(
      this->BricksData.Bricks.end(), it->Bricks.begin(), it->Bricks.end());
    this->BrickScalarMin.insert(
      this->BrickScalarMin.end(), it->BrickScalarMin.begin(), it->BrickScalarMin.end());
    this->BrickScalarMax.insert(
      this->BrickScalarMax.end(), it->BrickScalarMax.begin(), it->BrickScalarMax.end());
  }
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::CollectCells(std::vector<CollectedCell>& cells)
{
  vtkDataArray* inScalars =
    this->HyperTreeGrid->GetCellData() ? this->HyperTreeGrid->GetCellData()->GetScalars() : nullptr;
  if (!inScalars)
  {
    vtkWarningMacro("No cell scalars found in HyperTreeGrid.");
    return;
  }

  // Fetch interface arrays if the HTG declares interfaces
  vtkDataArray* inInterfaceNormals = nullptr;
  vtkDataArray* inInterfaceIntercepts = nullptr;
  if (this->HyperTreeGrid->GetHasInterface())
  {
    const char* normalsName = this->HyperTreeGrid->GetInterfaceNormalsName();
    const char* interceptsName = this->HyperTreeGrid->GetInterfaceInterceptsName();
    if (normalsName && interceptsName && this->HyperTreeGrid->GetCellData())
    {
      inInterfaceNormals = this->HyperTreeGrid->GetCellData()->GetArray(normalsName);
      inInterfaceIntercepts = this->HyperTreeGrid->GetCellData()->GetArray(interceptsName);
    }
  }

  this->EmitInterfaceData = (inInterfaceNormals && inInterfaceIntercepts);
  this->BricksData.HasInterfaceData = this->EmitInterfaceData;
  this->CollectedInterface.clear();

  vtkIdType numTrees = this->HyperTreeGrid->GetMaxNumberOfTrees();
  vtkSMPThreadLocal<ThreadLocalCells> tlsCells;
  vtkSMPTools::For(0, numTrees,
    [&](vtkIdType start, vtkIdType end)
    {
      auto& local = tlsCells.Local();
      for (vtkIdType treeId = start; treeId < end; ++treeId)
      {
        auto cursor = vtkSmartPointer<vtkHyperTreeGridNonOrientedGeometryCursor>::New();
        cursor->Initialize(this->HyperTreeGrid, treeId);
        this->CollectCellsRecursive(cursor, inScalars, inInterfaceNormals, inInterfaceIntercepts,
          local.Cells, local.Interface, local.MaxLevel);
      }
    });

  // Merge thread-local results
  size_t totalCells = 0;
  for (auto it = tlsCells.begin(); it != tlsCells.end(); ++it)
  {
    totalCells += it->Cells.size();
    this->BricksData.MaxLevel = std::max(this->BricksData.MaxLevel, it->MaxLevel);
  }
  cells.reserve(totalCells);
  if (this->EmitInterfaceData)
  {
    this->CollectedInterface.reserve(totalCells * 6);
  }
  for (auto it = tlsCells.begin(); it != tlsCells.end(); ++it)
  {
    cells.insert(cells.end(), it->Cells.begin(), it->Cells.end());
    if (this->EmitInterfaceData)
    {
      this->CollectedInterface.insert(
        this->CollectedInterface.end(), it->Interface.begin(), it->Interface.end());
    }
  }
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::CollectCellsRecursive(
  vtkHyperTreeGridNonOrientedGeometryCursor* cursor, vtkDataArray* scalars,
  vtkDataArray* interfaceNormals, vtkDataArray* interfaceIntercepts,
  std::vector<CollectedCell>& cells, std::vector<float>& interface, unsigned int& maxLevel)
{
  if (!cursor->HasTree())
  {
    return;
  }

  if (cursor->IsMasked())
  {
    return;
  }

  // Depth limit: treat nodes at MaxTraversalDepth as leaves (coarser bricks)
  if (this->MaxTraversalDepth > 0 && cursor->GetLevel() >= this->MaxTraversalDepth)
  {
    vtkIdType nodeId = cursor->GetGlobalNodeIndex();
    CollectedCell cell;
    double bounds[6];
    cursor->GetBounds(bounds);
    for (int d = 0; d < 6; ++d)
    {
      cell.Bounds[d] = static_cast<float>(bounds[d]);
    }
    cell.Level = cursor->GetLevel();
    cell.Scalar = static_cast<float>(scalars->GetComponent(nodeId, 0));
    if (interfaceNormals && interfaceIntercepts)
    {
      double n[3], ic[3];
      interfaceNormals->GetTuple(nodeId, n);
      interfaceIntercepts->GetTuple(nodeId, ic);
      interface.insert(interface.end(),
        { static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2]),
          static_cast<float>(ic[0]), static_cast<float>(ic[1]),
          static_cast<float>(std::min(static_cast<int>(ic[2]), 2)) });
    }
    cells.push_back(cell);
    maxLevel = std::max(maxLevel, cell.Level);
    return;
  }

  if (cursor->IsLeaf())
  {
    vtkIdType nodeId = cursor->GetGlobalNodeIndex();

    CollectedCell cell;
    double bounds[6];
    cursor->GetBounds(bounds);
    for (int d = 0; d < 6; ++d)
    {
      cell.Bounds[d] = static_cast<float>(bounds[d]);
    }
    cell.Level = cursor->GetLevel();
    cell.Scalar = static_cast<float>(scalars->GetComponent(nodeId, 0));

    // Populate interface data if arrays are available
    if (interfaceNormals && interfaceIntercepts)
    {
      double n[3], ic[3];
      interfaceNormals->GetTuple(nodeId, n);
      interfaceIntercepts->GetTuple(nodeId, ic);
      interface.insert(interface.end(),
        { static_cast<float>(n[0]), static_cast<float>(n[1]), static_cast<float>(n[2]),
          static_cast<float>(ic[0]), static_cast<float>(ic[1]),
          static_cast<float>(std::min(static_cast<int>(ic[2]), 2)) });
    }

    cells.push_back(cell);
    maxLevel = std::max(maxLevel, cell.Level);
    return;
  }

  vtkIdType numChildren = cursor->GetNumberOfChildren();
  for (vtkIdType childIdx = 0; childIdx < numChildren; ++childIdx)
  {
    cursor->ToChild(childIdx);
    this->CollectCellsRecursive(
      cursor, scalars, interfaceNormals, interfaceIntercepts, cells, interface, maxLevel);
    cursor->ToParent();
  }
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::BuildBricksKDTree(
  std::vector<CollectedCell>& cells, size_t start, size_t end, ThreadLocalBricks& tls)
{
  size_t count = end - start;
  if (count == 0)
  {
    return;
  }

  // Compute bounding box of cells[start..end)
  double boxMin[3] = { std::numeric_limits<double>::max(), std::numeric_limits<double>::max(),
    std::numeric_limits<double>::max() };
  double boxMax[3] = { std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
    std::numeric_limits<double>::lowest() };
  for (size_t i = start; i < end; ++i)
  {
    for (int d = 0; d < 3; ++d)
    {
      boxMin[d] = std::min(boxMin[d], static_cast<double>(cells[i].Bounds[2 * d]));
      boxMax[d] = std::max(boxMax[d], static_cast<double>(cells[i].Bounds[2 * d + 1]));
    }
  }

  // Cells are pre-sorted by level, so first == last means all same level
  unsigned int firstLevel = cells[start].Level;
  bool sameLevel = (cells[end - 1].Level == firstLevel);

  if (sameLevel)
  {
    // Compute cell size (all cells same level → same size)
    double cellSize[3] = { static_cast<double>(cells[start].Bounds[1]) -
        static_cast<double>(cells[start].Bounds[0]),
      static_cast<double>(cells[start].Bounds[3]) - static_cast<double>(cells[start].Bounds[2]),
      static_cast<double>(cells[start].Bounds[5]) - static_cast<double>(cells[start].Bounds[4]) };

    // Expected grid dimensions
    unsigned int dims[3] = { 1, 1, 1 };
    for (int d = 0; d < 3; ++d)
    {
      if (cellSize[d] > CELL_SIZE_EPSILON)
      {
        dims[d] = static_cast<unsigned int>(std::lround((boxMax[d] - boxMin[d]) / cellSize[d]));
      }
    }

    // Check if cells fill the bounding box (no holes)
    bool fillsBox = (count == static_cast<size_t>(dims[0]) * dims[1] * dims[2]);
    if (fillsBox && dims[0] > 0 && dims[1] > 0 && dims[2] > 0)
    {
      // Verify with reusable occupancy buffer
      size_t gridSize = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
      tls.OccupancyBuffer.assign(gridSize, 0);
      for (size_t i = start; i < end; ++i)
      {
        unsigned int ix = 0, iy = 0, iz = 0;
        if (cellSize[0] > CELL_SIZE_EPSILON)
        {
          ix = static_cast<unsigned int>(
            std::lround((static_cast<double>(cells[i].Bounds[0]) - boxMin[0]) / cellSize[0]));
        }
        if (cellSize[1] > CELL_SIZE_EPSILON)
        {
          iy = static_cast<unsigned int>(
            std::lround((static_cast<double>(cells[i].Bounds[2]) - boxMin[1]) / cellSize[1]));
        }
        if (cellSize[2] > CELL_SIZE_EPSILON)
        {
          iz = static_cast<unsigned int>(
            std::lround((static_cast<double>(cells[i].Bounds[4]) - boxMin[2]) / cellSize[2]));
        }
        if (ix < dims[0] && iy < dims[1] && iz < dims[2])
        {
          tls.OccupancyBuffer[ix + iy * dims[0] + iz * dims[0] * dims[1]] = 1;
        }
      }
      for (size_t i = 0; i < gridSize; ++i)
      {
        if (!tls.OccupancyBuffer[i])
        {
          fillsBox = false;
          break;
        }
      }
    }

    const bool withinLimits =
      dims[0] <= MAX_BRICK_WIDTH && dims[1] <= MAX_BRICK_WIDTH && dims[2] <= MAX_BRICK_WIDTH;

    if (fillsBox && withinLimits)
    {
      this->TryCreateBrick(cells, start, end, boxMin, boxMax, tls);
      return;
    }
  }

  // Single cell: create a 1x1x1 brick
  if (count == 1)
  {
    this->TryCreateBrick(cells, start, end, boxMin, boxMax, tls);
    return;
  }

  // Find longest axis of bounding box
  double extents[3] = { boxMax[0] - boxMin[0], boxMax[1] - boxMin[1], boxMax[2] - boxMin[2] };
  int splitAxis = 0;
  if (extents[1] > extents[0])
  {
    splitAxis = 1;
  }
  if (extents[2] > extents[splitAxis])
  {
    splitAxis = 2;
  }

  // Find coarsest cell width along split axis (largest cell = lowest VTK level)
  double coarsestWidth = 0.0;
  for (size_t i = start; i < end; ++i)
  {
    double w = static_cast<double>(cells[i].Bounds[2 * splitAxis + 1]) -
      static_cast<double>(cells[i].Bounds[2 * splitAxis]);
    coarsestWidth = std::max(coarsestWidth, w);
  }

  // Split position: midpoint rounded to cell-width multiple
  double splitPos = (boxMin[splitAxis] + boxMax[splitAxis]) * 0.5;
  if (coarsestWidth > CELL_SIZE_EPSILON)
  {
    splitPos = boxMin[splitAxis] +
      std::round((splitPos - boxMin[splitAxis]) / coarsestWidth) * coarsestWidth;
  }

  // Ensure split is strictly inside the box
  if (splitPos <= boxMin[splitAxis] || splitPos >= boxMax[splitAxis])
  {
    // Cannot split, emit single-cell bricks
    for (size_t i = start; i < end; ++i)
    {
      double cMin[3] = { static_cast<double>(cells[i].Bounds[0]),
        static_cast<double>(cells[i].Bounds[2]), static_cast<double>(cells[i].Bounds[4]) };
      double cMax[3] = { static_cast<double>(cells[i].Bounds[1]),
        static_cast<double>(cells[i].Bounds[3]), static_cast<double>(cells[i].Bounds[5]) };
      this->TryCreateBrick(cells, i, i + 1, cMin, cMax, tls);
    }
    return;
  }

  // Partition cells: left if center < split, right otherwise
  size_t mid = start;
  for (size_t i = start; i < end; ++i)
  {
    double center = (static_cast<double>(cells[i].Bounds[2 * splitAxis]) +
                      static_cast<double>(cells[i].Bounds[2 * splitAxis + 1])) *
      0.5;
    if (center < splitPos)
    {
      std::swap(cells[i], cells[mid]);
      if (this->EmitInterfaceData)
      {
        for (int k = 0; k < 6; ++k)
        {
          std::swap(this->CollectedInterface[i * 6 + k], this->CollectedInterface[mid * 6 + k]);
        }
      }
      ++mid;
    }
  }

  if (mid == start || mid == end)
  {
    for (size_t i = start; i < end; ++i)
    {
      double cMin[3] = { static_cast<double>(cells[i].Bounds[0]),
        static_cast<double>(cells[i].Bounds[2]), static_cast<double>(cells[i].Bounds[4]) };
      double cMax[3] = { static_cast<double>(cells[i].Bounds[1]),
        static_cast<double>(cells[i].Bounds[3]), static_cast<double>(cells[i].Bounds[5]) };
      this->TryCreateBrick(cells, i, i + 1, cMin, cMax, tls);
    }
    return;
  }

  this->BuildBricksKDTree(cells, start, mid, tls);
  this->BuildBricksKDTree(cells, mid, end, tls);
}

//------------------------------------------------------------------------------
bool vtkHyperTreeGridToBricksHelper::TryCreateBrick(const std::vector<CollectedCell>& cells,
  size_t start, size_t end, const double boxMin[3], const double boxMax[3], ThreadLocalBricks& tls)
{
  size_t count = end - start;
  if (count == 0)
  {
    return false;
  }

  double cellSize[3] = { 1.0, 1.0, 1.0 };
  unsigned int dims[3] = { 1, 1, 1 };

  if (count > 1)
  {
    cellSize[0] =
      static_cast<double>(cells[start].Bounds[1]) - static_cast<double>(cells[start].Bounds[0]);
    cellSize[1] =
      static_cast<double>(cells[start].Bounds[3]) - static_cast<double>(cells[start].Bounds[2]);
    cellSize[2] =
      static_cast<double>(cells[start].Bounds[5]) - static_cast<double>(cells[start].Bounds[4]);
    for (int d = 0; d < 3; ++d)
    {
      if (cellSize[d] > CELL_SIZE_EPSILON)
      {
        dims[d] = static_cast<unsigned int>(std::lround((boxMax[d] - boxMin[d]) / cellSize[d]));
        dims[d] = std::max(dims[d], 1u);
      }
    }
  }

  vtkHTGBrick brick;
  brick.Bounds[0] = static_cast<float>(boxMin[0]);
  brick.Bounds[1] = static_cast<float>(boxMax[0]);
  brick.Bounds[2] = static_cast<float>(boxMin[1]);
  brick.Bounds[3] = static_cast<float>(boxMax[1]);
  brick.Bounds[4] = static_cast<float>(boxMin[2]);
  brick.Bounds[5] = static_cast<float>(boxMax[2]);
  brick.Level = cells[start].Level;
  brick.Dims[0] = dims[0];
  brick.Dims[1] = dims[1];
  brick.Dims[2] = dims[2];
  brick.ScalarOffset = static_cast<unsigned int>(tls.Scalars.size());
  brick.InterfaceOffset = static_cast<unsigned int>(tls.InterfaceData.size());

  // Row-major scalar grid (x + y*Nx + z*Nx*Ny); per-brick scalar range is
  // accumulated in the same pass for the ABR stage.
  size_t gridSize = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
  size_t scalarOffset = tls.Scalars.size();
  tls.Scalars.resize(scalarOffset + gridSize, 0.0f);

  size_t ifaceOffset = tls.InterfaceData.size();
  if (this->EmitInterfaceData)
  {
    tls.InterfaceData.resize(ifaceOffset + gridSize * 6, 0.0f);
    // Default all cells to pure (type=2) so unwritten positions are safe
    for (size_t i = 0; i < gridSize; ++i)
    {
      tls.InterfaceData[ifaceOffset + i * 6 + 5] = 2.0f;
    }
  }

  float smin = std::numeric_limits<float>::max();
  float smax = std::numeric_limits<float>::lowest();

  for (size_t i = start; i < end; ++i)
  {
    unsigned int ix = 0, iy = 0, iz = 0;
    if (count > 1 && cellSize[0] > CELL_SIZE_EPSILON)
    {
      ix = static_cast<unsigned int>(
        std::lround((static_cast<double>(cells[i].Bounds[0]) - boxMin[0]) / cellSize[0]));
    }
    if (count > 1 && cellSize[1] > CELL_SIZE_EPSILON)
    {
      iy = static_cast<unsigned int>(
        std::lround((static_cast<double>(cells[i].Bounds[2]) - boxMin[1]) / cellSize[1]));
    }
    if (count > 1 && cellSize[2] > CELL_SIZE_EPSILON)
    {
      iz = static_cast<unsigned int>(
        std::lround((static_cast<double>(cells[i].Bounds[4]) - boxMin[2]) / cellSize[2]));
    }
    if (ix < dims[0] && iy < dims[1] && iz < dims[2])
    {
      size_t cellIdx = ix + iy * dims[0] + iz * dims[0] * dims[1];
      tls.Scalars[scalarOffset + cellIdx] = cells[i].Scalar;
      smin = std::min(smin, cells[i].Scalar);
      smax = std::max(smax, cells[i].Scalar);

      // Store interface data: [nx, ny, nz, d1, d2, type]
      if (this->EmitInterfaceData)
      {
        size_t ifaceBase = ifaceOffset + cellIdx * 6;
        const size_t src = i * 6;
        tls.InterfaceData[ifaceBase + 0] = this->CollectedInterface[src + 0];
        tls.InterfaceData[ifaceBase + 1] = this->CollectedInterface[src + 1];
        tls.InterfaceData[ifaceBase + 2] = this->CollectedInterface[src + 2];
        tls.InterfaceData[ifaceBase + 3] = this->CollectedInterface[src + 3];
        tls.InterfaceData[ifaceBase + 4] = this->CollectedInterface[src + 4];
        tls.InterfaceData[ifaceBase + 5] = this->CollectedInterface[src + 5];
      }
    }
  }

  tls.Bricks.push_back(brick);
  tls.BrickScalarMin.push_back(smin);
  tls.BrickScalarMax.push_back(smax);
  return true;
}

//------------------------------------------------------------------------------
void vtkHyperTreeGridToBricksHelper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "HyperTreeGrid: " << this->HyperTreeGrid << "\n";
  os << indent << "Bricks: " << this->BricksData.Bricks.size() << "\n";
  os << indent << "ABRs: " << this->BricksData.ABRs.size() << "\n";
  os << indent << "BVH Nodes: " << this->BricksData.BVHNodes.size() << "\n";
}
VTK_ABI_NAMESPACE_END
