// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAMRToBricksHelper.h"

#include "vtkDataObject.h"
#include "vtkHyperTreeGrid.h"
#include "vtkHyperTreeGridToBricksHelper.h"
#include "vtkOverlappingAMR.h"
#include "vtkOverlappingAMRToBricksHelper.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>

VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
vtkAMRToBricksHelper::vtkAMRToBricksHelper()
{
  this->BricksData.MaxLevel = 0;
}

//------------------------------------------------------------------------------
vtkAMRToBricksHelper::~vtkAMRToBricksHelper() = default;

//------------------------------------------------------------------------------
vtkSmartPointer<vtkAMRToBricksHelper> vtkAMRToBricksHelper::NewForInput(vtkDataObject* input)
{
  if (auto* htg = vtkHyperTreeGrid::SafeDownCast(input))
  {
    vtkSmartPointer<vtkHyperTreeGridToBricksHelper> helper =
      vtkSmartPointer<vtkHyperTreeGridToBricksHelper>::New();
    helper->SetHyperTreeGrid(htg);
    return vtkSmartPointer<vtkAMRToBricksHelper>(helper);
  }
  if (auto* amr = vtkOverlappingAMR::SafeDownCast(input))
  {
    vtkSmartPointer<vtkOverlappingAMRToBricksHelper> helper =
      vtkSmartPointer<vtkOverlappingAMRToBricksHelper>::New();
    helper->SetOverlappingAMR(amr);
    return vtkSmartPointer<vtkAMRToBricksHelper>(helper);
  }
  return nullptr;
}

//------------------------------------------------------------------------------
vtkAMRToBricksHelper::vtkExaBricks vtkAMRToBricksHelper::BuildBricks()
{
  // Clear existing structures
  this->BricksData.Bricks.clear();
  this->BricksData.Scalars.clear();
  this->BricksData.InterfaceData.clear();
  this->BricksData.ABRs.clear();
  this->BricksData.ABRBrickLists.clear();
  this->BricksData.BVHNodes.clear();
  this->BricksData.MaxLevel = 0;
  this->BricksData.ScalarMin = 0.0f;
  this->BricksData.ScalarMax = 0.0f;
  this->BrickScalarMin.clear();
  this->BrickScalarMax.clear();

  // 1 + 2 (input-specific): collect cells/patches and group into bricks
  this->CollectInput();
  this->BuildBricksFromInput();

  if (this->BricksData.Bricks.empty())
  {
    return std::move(this->BricksData);
  }

  this->ComputeGlobalBounds();
  this->ComputeScalarRange();

  // 3: Build Active Brick Regions (Section 3.2)
  this->BuildABRs();

  // 4: Build BVH over ABRs (Section 3.3), leaves reference ABR indices
  this->BuildBVH();

  return std::move(this->BricksData);
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::ComputeGlobalBounds()
{
  if (this->BricksData.Bricks.empty())
  {
    return;
  }
  for (int d = 0; d < 3; ++d)
  {
    this->BricksData.GlobalBounds[2 * d] = std::numeric_limits<float>::max();
    this->BricksData.GlobalBounds[2 * d + 1] = std::numeric_limits<float>::lowest();
  }
  for (const auto& brick : this->BricksData.Bricks)
  {
    for (int d = 0; d < 3; ++d)
    {
      this->BricksData.GlobalBounds[2 * d] =
        std::min(this->BricksData.GlobalBounds[2 * d], brick.Bounds[2 * d]);
      this->BricksData.GlobalBounds[2 * d + 1] =
        std::max(this->BricksData.GlobalBounds[2 * d + 1], brick.Bounds[2 * d + 1]);
    }
  }
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::ComputeScalarRange()
{
  // Global scalar range over valid cells only: per-brick min/max exclude the
  // BLANKED_CELL_SENTINEL stored for blanked cells inside partially-blanked bricks,
  // so the shader's color/opacity range is not corrupted.
  if (this->BrickScalarMin.empty())
  {
    return;
  }
  this->BricksData.ScalarMin =
    *std::min_element(this->BrickScalarMin.begin(), this->BrickScalarMin.end());
  this->BricksData.ScalarMax =
    *std::max_element(this->BrickScalarMax.begin(), this->BrickScalarMax.end());
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::BuildABRs()
{
  size_t numBricks = this->BricksData.Bricks.size();
  if (numBricks == 0)
  {
    return;
  }

  // Create one support fragment per brick
  std::vector<SupportFragment> fragments(numBricks);
  float gMin[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
    std::numeric_limits<float>::max() };
  float gMax[3] = { std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
    std::numeric_limits<float>::lowest() };

  for (size_t i = 0; i < numBricks; ++i)
  {
    const auto& brick = this->BricksData.Bricks[i];

    // Cell width per dimension
    float cellW[3] = { (brick.Bounds[1] - brick.Bounds[0]) / std::max(brick.Dims[0], 1u),
      (brick.Bounds[3] - brick.Bounds[2]) / std::max(brick.Dims[1], 1u),
      (brick.Bounds[5] - brick.Bounds[4]) / std::max(brick.Dims[2], 1u) };

    // Support = brick bounds + half cell width in each direction
    fragments[i].Min[0] = brick.Bounds[0] - cellW[0] * 0.5f;
    fragments[i].Min[1] = brick.Bounds[2] - cellW[1] * 0.5f;
    fragments[i].Min[2] = brick.Bounds[4] - cellW[2] * 0.5f;
    fragments[i].Max[0] = brick.Bounds[1] + cellW[0] * 0.5f;
    fragments[i].Max[1] = brick.Bounds[3] + cellW[1] * 0.5f;
    fragments[i].Max[2] = brick.Bounds[5] + cellW[2] * 0.5f;
    fragments[i].BrickID = static_cast<unsigned int>(i);

    for (int d = 0; d < 3; ++d)
    {
      gMin[d] = std::min(gMin[d], fragments[i].Min[d]);
      gMax[d] = std::max(gMax[d], fragments[i].Max[d]);
    }
  }

  // Recursively subdivide support fragments into ABRs
  this->BuildABRsRecursive(std::move(fragments), gMin, gMax);
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::CreateABRLeaf(
  const std::vector<SupportFragment>& fragments, const float regionMin[3], const float regionMax[3])
{
  size_t count = fragments.size();

  vtkExaABR abr;
  abr.Bounds[0] = regionMin[0];
  abr.Bounds[1] = regionMax[0];
  abr.Bounds[2] = regionMin[1];
  abr.Bounds[3] = regionMax[1];
  abr.Bounds[4] = regionMin[2];
  abr.Bounds[5] = regionMax[2];
  abr.BrickListOffset = static_cast<unsigned int>(this->BricksData.ABRBrickLists.size());
  abr.BrickCount = static_cast<unsigned int>(count);

  for (const auto& frag : fragments)
  {
    unsigned int brickID = frag.BrickID;
    abr.ScalarMin = std::min(abr.ScalarMin, this->BrickScalarMin[brickID]);
    abr.ScalarMax = std::max(abr.ScalarMax, this->BrickScalarMax[brickID]);

    const auto& brick = this->BricksData.Bricks[brickID];
    float cellW = std::min({ (brick.Bounds[1] - brick.Bounds[0]) / std::max(brick.Dims[0], 1u),
      (brick.Bounds[3] - brick.Bounds[2]) / std::max(brick.Dims[1], 1u),
      (brick.Bounds[5] - brick.Bounds[4]) / std::max(brick.Dims[2], 1u) });
    abr.FinestCellWidth = std::min(abr.FinestCellWidth, cellW);
  }

  // Store active brick IDs
  this->BricksData.ABRBrickLists.reserve(fragments.size());
  for (const auto& frag : fragments)
  {
    this->BricksData.ABRBrickLists.push_back(frag.BrickID);
  }

  this->BricksData.ABRs.push_back(abr);
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::BuildABRsRecursive(
  std::vector<SupportFragment> fragments, const float regionMin[3], const float regionMax[3])
{
  size_t count = fragments.size();

  // Few fragments left: stop subdividing (bounds the duplication of
  // fragments spanning a split plane in tightly overlapping grids).
  if (count <= MIN_ABR_FRAGMENTS)
  {
    this->CreateABRLeaf(fragments, regionMin, regionMax);
    return;
  }

  float regionCenter[3] = { (regionMin[0] + regionMax[0]) * 0.5f,
    (regionMin[1] + regionMax[1]) * 0.5f, (regionMin[2] + regionMax[2]) * 0.5f };
  float regionExtent[3] = { regionMax[0] - regionMin[0], regionMax[1] - regionMin[1],
    regionMax[2] - regionMin[2] };

  // Sort dimensions by extent (widest first)
  int dimOrder[3] = { 0, 1, 2 };
  for (int i = 0; i < 2; ++i)
  {
    for (int j = i + 1; j < 3; ++j)
    {
      if (regionExtent[dimOrder[j]] > regionExtent[dimOrder[i]])
      {
        std::swap(dimOrder[i], dimOrder[j]);
      }
    }
  }

  // Find split plane: fragment boundary closest to center, widest dim first
  float splitPos = 0.0f;
  int splitDim = -1;
  float bestDist = std::numeric_limits<float>::max();

  for (int di = 0; di < 3; ++di)
  {
    int dim = dimOrder[di];

    for (size_t i = 0; i < count; ++i)
    {
      // Min face of support box (if strictly inside region)
      if (fragments[i].Min[dim] > regionMin[dim] && fragments[i].Min[dim] < regionMax[dim])
      {
        float dist = std::abs(fragments[i].Min[dim] - regionCenter[dim]);
        if (dist < bestDist)
        {
          bestDist = dist;
          splitPos = fragments[i].Min[dim];
          splitDim = dim;
        }
      }
      // Max face of support box
      if (fragments[i].Max[dim] > regionMin[dim] && fragments[i].Max[dim] < regionMax[dim])
      {
        float dist = std::abs(fragments[i].Max[dim] - regionCenter[dim]);
        if (dist < bestDist)
        {
          bestDist = dist;
          splitPos = fragments[i].Max[dim];
          splitDim = dim;
        }
      }
    }

    // If we found a split in the widest dimension, use it
    if (splitDim >= 0)
    {
      break;
    }
  }

  if (splitDim < 0)
  {
    this->CreateABRLeaf(fragments, regionMin, regionMax);
    return;
  }

  std::vector<SupportFragment> leftFrags, rightFrags;
  leftFrags.reserve(fragments.size());
  rightFrags.reserve(fragments.size());
  for (const auto& frag : fragments)
  {
    if (frag.Min[splitDim] < splitPos)
    {
      leftFrags.push_back(frag);
    }
    if (frag.Max[splitDim] > splitPos)
    {
      rightFrags.push_back(frag);
    }
  }

  // Split is counterproductive if most fragments span the plane: make a leaf.
  if (leftFrags.size() + rightFrags.size() > count + count / 2)
  {
    this->CreateABRLeaf(fragments, regionMin, regionMax);
    return;
  }

  // Sub-regions
  float leftMin[3] = { regionMin[0], regionMin[1], regionMin[2] };
  float leftMax[3] = { regionMax[0], regionMax[1], regionMax[2] };
  leftMax[splitDim] = splitPos;

  float rightMin[3] = { regionMin[0], regionMin[1], regionMin[2] };
  float rightMax[3] = { regionMax[0], regionMax[1], regionMax[2] };
  rightMin[splitDim] = splitPos;

  if (!leftFrags.empty())
  {
    this->BuildABRsRecursive(std::move(leftFrags), leftMin, leftMax);
  }
  if (!rightFrags.empty())
  {
    this->BuildABRsRecursive(std::move(rightFrags), rightMin, rightMax);
  }
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::BuildBVH()
{
  // BVH is built over ABRs (paper §3.3): leaf RightIndex is an ABR index
  size_t numABRs = this->BricksData.ABRs.size();
  if (numABRs == 0)
  {
    return;
  }

  // Build index array
  std::vector<uint32_t> indices(numABRs);
  std::iota(indices.begin(), indices.end(), 0);

  // Pre-allocate: binary tree with N leaves has 2N-1 nodes
  this->BricksData.BVHNodes.resize(2 * numABRs - 1);

  std::atomic<uint32_t> nodeCounter{ 0 };
  this->BuildBVHRecursive(indices, 0, numABRs, nodeCounter);
}

//------------------------------------------------------------------------------
int32_t vtkAMRToBricksHelper::BuildBVHRecursive(
  std::vector<uint32_t>& indices, size_t start, size_t end, std::atomic<uint32_t>& nodeCounter)
{
  size_t count = end - start;
  if (count == 0)
  {
    return -1;
  }

  uint32_t nodeIndex = nodeCounter.fetch_add(1, std::memory_order_relaxed);

  auto& node = this->BricksData.BVHNodes[nodeIndex];

  // Compute bounds of ABRs in current range
  for (int d = 0; d < 3; ++d)
  {
    node.BoundsMin[d] = std::numeric_limits<float>::max();
    node.BoundsMax[d] = std::numeric_limits<float>::lowest();
  }

  for (size_t i = start; i < end; ++i)
  {
    uint32_t abrIdx = indices[i];
    const auto& abr = this->BricksData.ABRs[abrIdx];
    for (int d = 0; d < 3; ++d)
    {
      node.BoundsMin[d] = std::min(node.BoundsMin[d], abr.Bounds[2 * d]);
      node.BoundsMax[d] = std::max(node.BoundsMax[d], abr.Bounds[2 * d + 1]);
    }
  }

  // Leaf: single ABR, RightIndex is the ABR index
  if (count == 1)
  {
    node.LeftIndex = -1;
    node.RightIndex = static_cast<int32_t>(indices[start]);
    return static_cast<int32_t>(nodeIndex);
  }

  // Split along longest axis at median
  float extentX = node.BoundsMax[0] - node.BoundsMin[0];
  float extentY = node.BoundsMax[1] - node.BoundsMin[1];
  float extentZ = node.BoundsMax[2] - node.BoundsMin[2];
  int axis = 0;
  if (extentY > extentX && extentY >= extentZ)
  {
    axis = 1;
  }
  else if (extentZ > extentX && extentZ >= extentY)
  {
    axis = 2;
  }

  size_t mid = start + count / 2;
  std::nth_element(indices.begin() + start, indices.begin() + mid, indices.begin() + end,
    [this, axis](uint32_t a, uint32_t b)
    {
      float centerA = (this->BricksData.ABRs[a].Bounds[axis * 2] +
                        this->BricksData.ABRs[a].Bounds[axis * 2 + 1]) *
        0.5f;
      float centerB = (this->BricksData.ABRs[b].Bounds[axis * 2] +
                        this->BricksData.ABRs[b].Bounds[axis * 2 + 1]) *
        0.5f;
      return centerA < centerB;
    });

  int32_t leftChild = this->BuildBVHRecursive(indices, start, mid, nodeCounter);
  int32_t rightChild = this->BuildBVHRecursive(indices, mid, end, nodeCounter);

  node.LeftIndex = leftChild;
  node.RightIndex = rightChild;

  return static_cast<int32_t>(nodeIndex);
}

//------------------------------------------------------------------------------
void vtkAMRToBricksHelper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Bricks: " << this->BricksData.Bricks.size() << "\n";
  os << indent << "ABRs: " << this->BricksData.ABRs.size() << "\n";
  os << indent << "BVH Nodes: " << this->BricksData.BVHNodes.size() << "\n";
}

VTK_ABI_NAMESPACE_END
