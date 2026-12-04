// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkOverlappingAMRToBricksHelper.h"

#include "vtkAMRBox.h"
#include "vtkAMRUtilities.h"
#include "vtkCellData.h"
#include "vtkDataArray.h"
#include "vtkDataSet.h"
#include "vtkDataSetAttributes.h"
#include "vtkImageData.h"
#include "vtkObjectFactory.h"
#include "vtkOverlappingAMR.h"
#include "vtkPointData.h"
#include "vtkSmartPointer.h"
#include "vtkUniformGrid.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkOverlappingAMRToBricksHelper);

//------------------------------------------------------------------------------
void vtkOverlappingAMRToBricksHelper::SetOverlappingAMR(vtkOverlappingAMR* amr)
{
  if (this->AMR != amr)
  {
    this->AMR = amr;
    this->Modified();
  }
}

//------------------------------------------------------------------------------
void vtkOverlappingAMRToBricksHelper::CollectInput()
{
  if (!this->AMR)
  {
    vtkWarningMacro("Cannot BuildBricks: OverlappingAMR is not set.");
    return;
  }

  // Blank cells covered by finer levels so only the finest level contributes
  // (the AMR equivalent of HTG masking), then collect patches as bricks.
  vtkAMRUtilities::BlankCells(this->AMR);
  this->CollectBricks();
}

//------------------------------------------------------------------------------
void vtkOverlappingAMRToBricksHelper::CollectBricks()
{
  unsigned int numLevels = this->AMR->GetNumberOfLevels();
  this->BricksData.MaxLevel = numLevels > 0 ? numLevels - 1 : 0;

  for (unsigned int level = 0; level < numLevels; ++level)
  {
    unsigned int numBlocks = this->AMR->GetNumberOfBlocks(level);

    for (unsigned int block = 0; block < numBlocks; ++block)
    {
      vtkDataSet* grid = this->AMR->GetPartition(level, block);
      if (!grid)
      {
        continue;
      }

      // Get cell data scalars (prefer cell data, fall back to point data)
      vtkDataArray* scalars = nullptr;
      bool isCellData = false;
      if (grid->GetCellData())
      {
        scalars = grid->GetCellData()->GetScalars();
        if (scalars)
        {
          isCellData = true;
        }
      }
      if (!scalars && grid->GetPointData())
      {
        scalars = grid->GetPointData()->GetScalars();
      }
      if (!scalars)
      {
        vtkWarningMacro("No scalars found in AMR block (level " << level << ", block " << block
                                                                << "). Skipping.");
        continue;
      }

      // Ghost/blanked cell array (set by vtkAMRUtilities::BlankCells)
      vtkUnsignedCharArray* ghostArray = grid->GetCellGhostArray();

      // Cell dimensions from AMRBox (works for both vtkUniformGrid and vtkRectilinearGrid)
      const vtkAMRBox& box = this->AMR->GetAMRBox(level, block);
      if (box.IsInvalid() || box.Empty())
      {
        continue;
      }
      int cellDims[3];
      box.GetNumberOfCells(cellDims);
      // Node dimensions for point-data indexing
      int nodeDims[3];
      box.GetNumberOfNodes(nodeDims);

      double patchBounds[6];
      grid->GetBounds(patchBounds);
      double gridOrigin[3] = { patchBounds[0], patchBounds[2], patchBounds[4] };
      double cellSize[3] = { (patchBounds[1] - patchBounds[0]) / std::max(cellDims[0], 1),
        (patchBounds[3] - patchBounds[2]) / std::max(cellDims[1], 1),
        (patchBounds[5] - patchBounds[4]) / std::max(cellDims[2], 1) };

      // Subdivide into MAX_BRICK_WIDTH sub-bricks; blanked cells are skipped
      // per-cell below and fully-blanked sub-bricks dropped, without degrading
      // the whole patch to 1x1x1 bricks.
      unsigned int brickWidth = MAX_BRICK_WIDTH;
      // Build bricks from this patch
      unsigned int uCellDims[3] = { static_cast<unsigned int>(cellDims[0]),
        static_cast<unsigned int>(cellDims[1]), static_cast<unsigned int>(cellDims[2]) };
      unsigned int numBrickX = (uCellDims[0] + brickWidth - 1) / brickWidth;
      unsigned int numBrickY = (uCellDims[1] + brickWidth - 1) / brickWidth;
      unsigned int numBrickZ = (uCellDims[2] + brickWidth - 1) / brickWidth;

      for (unsigned int bz = 0; bz < numBrickZ; ++bz)
      {
        for (unsigned int by = 0; by < numBrickY; ++by)
        {
          for (unsigned int bx = 0; bx < numBrickX; ++bx)
          {
            unsigned int cellStart[3] = { bx * brickWidth, by * brickWidth, bz * brickWidth };
            unsigned int cellEnd[3] = { std::min((bx + 1) * brickWidth, uCellDims[0]),
              std::min((by + 1) * brickWidth, uCellDims[1]),
              std::min((bz + 1) * brickWidth, uCellDims[2]) };

            unsigned int brickDims[3] = { (cellEnd[0] - cellStart[0]), (cellEnd[1] - cellStart[1]),
              (cellEnd[2] - cellStart[2]) };

            if (brickDims[0] == 0 || brickDims[1] == 0 || brickDims[2] == 0)
            {
              continue;
            }

            // World-space bounds of this sub-brick
            vtkHTGBrick brick;
            brick.Bounds[0] = static_cast<float>(gridOrigin[0] + cellStart[0] * cellSize[0]);
            brick.Bounds[1] = static_cast<float>(gridOrigin[0] + cellEnd[0] * cellSize[0]);
            brick.Bounds[2] = static_cast<float>(gridOrigin[1] + cellStart[1] * cellSize[1]);
            brick.Bounds[3] = static_cast<float>(gridOrigin[1] + cellEnd[1] * cellSize[1]);
            brick.Bounds[4] = static_cast<float>(gridOrigin[2] + cellStart[2] * cellSize[2]);
            brick.Bounds[5] = static_cast<float>(gridOrigin[2] + cellEnd[2] * cellSize[2]);
            brick.Level = level;
            brick.Dims[0] = brickDims[0];
            brick.Dims[1] = brickDims[1];
            brick.Dims[2] = brickDims[2];
            brick.ScalarOffset = static_cast<unsigned int>(this->BricksData.Scalars.size());
            brick.InterfaceOffset =
              static_cast<unsigned int>(this->BricksData.InterfaceData.size());

            size_t gridSize = static_cast<size_t>(brickDims[0]) * brickDims[1] * brickDims[2];
            size_t scalarOffset = this->BricksData.Scalars.size();
            // Default to a sentinel below the transfer function range so any
            // unwritten (blanked) cells map to 0 opacity in the shader.
            this->BricksData.Scalars.resize(scalarOffset + gridSize, BLANKED_CELL_SENTINEL);

            // Interface data: AMR has no interface, so all cells are pure —
            // InterfaceData is left empty (saves 24 B/cell); the mapper binds
            // a dummy pure cell at binding 8 in that case.

            float smin = std::numeric_limits<float>::max();
            float smax = std::numeric_limits<float>::lowest();
            bool hasAnyValidCell = false;

            // Flatten scalars row-major into the sub-brick.
            for (unsigned int cz = 0; cz < brickDims[2]; ++cz)
            {
              for (unsigned int cy = 0; cy < brickDims[1]; ++cy)
              {
                for (unsigned int cx = 0; cx < brickDims[0]; ++cx)
                {
                  unsigned int globalCx = cellStart[0] + cx;
                  unsigned int globalCy = cellStart[1] + cy;
                  unsigned int globalCz = cellStart[2] + cz;

                  // Cell index in the patch grid
                  vtkIdType cellId = static_cast<vtkIdType>(
                    globalCz * cellDims[1] * cellDims[0] + globalCy * cellDims[0] + globalCx);

                  // Skip blanked (refined) cells.
                  if (ghostArray)
                  {
                    unsigned char ghostVal = ghostArray->GetValue(cellId);
                    if (ghostVal & vtkDataSetAttributes::REFINEDCELL)
                    {
                      continue;
                    }
                  }

                  // Get scalar value: cell data direct, point data nearest-node
                  float scalarVal;
                  if (isCellData)
                  {
                    scalarVal = static_cast<float>(scalars->GetTuple1(cellId));
                  }
                  else
                  {
                    // Point data: sample at nearest node (cell corner)
                    vtkIdType ptId = static_cast<vtkIdType>(
                      globalCz * nodeDims[0] * nodeDims[1] + globalCy * nodeDims[0] + globalCx);
                    scalarVal = static_cast<float>(scalars->GetTuple1(ptId));
                  }

                  size_t cellIdx = cx + cy * brickDims[0] + cz * brickDims[0] * brickDims[1];
                  this->BricksData.Scalars[scalarOffset + cellIdx] = scalarVal;
                  smin = std::min(smin, scalarVal);
                  smax = std::max(smax, scalarVal);
                  hasAnyValidCell = true;
                }
              }
            }

            if (!hasAnyValidCell)
            {
              this->BricksData.Scalars.resize(scalarOffset);
              continue;
            }

            this->BricksData.Bricks.push_back(brick);
            this->BrickScalarMin.push_back(smin);
            this->BrickScalarMax.push_back(smax);
          }
        }
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkOverlappingAMRToBricksHelper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "OverlappingAMR: " << this->AMR << "\n";
  os << indent << "Bricks: " << this->BricksData.Bricks.size() << "\n";
  os << indent << "ABRs: " << this->BricksData.ABRs.size() << "\n";
  os << indent << "BVH Nodes: " << this->BricksData.BVHNodes.size() << "\n";
}

VTK_ABI_NAMESPACE_END
