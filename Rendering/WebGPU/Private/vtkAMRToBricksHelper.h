// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkAMRToBricksHelper_h
#define vtkAMRToBricksHelper_h

#include "vtkObject.h"
#include "vtkSmartPointer.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

class vtkDataObject;

/**
 * @class vtkAMRToBricksHelper
 * @brief Common base converting AMR-like inputs (vtkHyperTreeGrid,
 *        vtkOverlappingAMR) into the three ExaBricks structures of Wald et
 *        al., "Ray Tracing Structured AMR Data Using ExaBricks", IEEE TVCG
 *        27(3), 2021:
 *
 * - Bricks (§3.1): compact same-level cell grids; scalars are direct
 *   array lookups, no tree traversal per sample.
 * - Active Brick Regions / ABRs (§3.2): non-overlapping regions that
 *   precompute which bricks' *support* (basis-function extent) covers them,
 *   with a scalar range for space skipping and the finest cell width.
 * - BVH over bricks (§3.3): the paper uses RTX; WebGPU has none, so the WGSL
 *   compute shader walks this BVH in software. Leaf RightIndex = brick index.
 *
 * Subclasses implement only CollectInput() (fill BricksData) and optionally
 * BuildBricksFromInput() (HTG: k-d tree; AMR patches are already bricks).
 * BuildBricks() is the template method running all stages.
 *
 * Level convention: VTK level 0 = coarsest, higher = finer (opposite of the
 * paper; "finest cell width" = smallest cell = highest VTK level).
 */
class vtkAMRToBricksHelper : public vtkObject
{
public:
  vtkTypeMacro(vtkAMRToBricksHelper, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Brick, paper §3.1, 3D grid of same-level cells filling its bounds.
   * Scalars are contiguous in the global array at ScalarOffset, row-major:
   *   scalars[ScalarOffset + x + y*Dims[0] + z*Dims[0]*Dims[1]]
   * 48 bytes, WGSL storage-buffer stride.
   */
  struct alignas(16) vtkExaBrick
  {
    float Bounds[6]; // World-space
    uint32_t Level;
    uint32_t Dims[3]; // Number of cells per axis (N, M, K)
    uint32_t ScalarOffset;
    uint32_t InterfaceOffset;
  };

  /**
   * ABR, paper §3.2, BrickListOffset + [0..BrickCount) indices into
   * ABRBrickLists. ScalarMin/ScalarMax bound any reconstructed sample in the
   * region; MaxOpacity is the max transfer-function opacity over that range
   * (used for space skipping, §4.1: fully transparent regions are skipped).
   * 48 bytes, WGSL storage-buffer stride.
   */
  struct alignas(16) vtkExaABR
  {
    float Bounds[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f }; // World-space bounds of this region
    float ScalarMin = std::numeric_limits<float>::max();
    float ScalarMax = std::numeric_limits<float>::lowest();
    float FinestCellWidth = std::numeric_limits<float>::max();
    uint32_t BrickListOffset = 0; // Offset into ABRBrickLists array
    uint32_t BrickCount = 0;
    float MaxOpacity = 0.0f; // Max opacity of the TF over [ScalarMin, ScalarMax]
  };

  /**
   * BVH node, paper §3.3, built over ABRs; leaf RightIndex = ABR index
   * (LeftIndex = -1).
   * 32 bytes, WGSL storage-buffer stride.
   */
  struct alignas(16) vtkExaBVHNode
  {
    float BoundsMin[3];
    int32_t LeftIndex; // -1 if leaf
    float BoundsMax[3];
    int32_t RightIndex;
  };

  /**
   * Result of BuildBricks: the three structures, ready for GPU upload.
   */
  struct vtkExaBricks
  {
    std::vector<vtkExaBrick> Bricks; // §3.1
    std::vector<float> Scalars;
    std::vector<float> InterfaceData;

    std::vector<vtkExaABR> ABRs;             // §3.2
    std::vector<unsigned int> ABRBrickLists; // Concatenated brick ID lists

    std::vector<vtkExaBVHNode> BVHNodes; // §3.3

    std::array<float, 6> GlobalBounds;
    unsigned int MaxLevel;

    // True when InterfaceData actually carries per-cell interface planes.
    // False (e.g. OverlappingAMR, or HTG without interface arrays) when all
    // cells are pure, InterfaceData is then left empty to save 24 B/cell.
    bool HasInterfaceData = false;

    // Global scalar range over VALID cells only (per-brick min/max already
    // exclude blanked/sentinel cells). Used for the color/opacity table so
    // sentinel values (-1e30) stored for blanked cells don't corrupt it.
    float ScalarMin = 0.0f;
    float ScalarMax = 0.0f;
  };

  // Backward-compatible aliases for the historical names.
  using vtkHTGBrick = vtkExaBrick;
  using vtkHTGABR = vtkExaABR;
  using vtkHTGBVHNode = vtkExaBVHNode;
  using vtkHTGBricks = vtkExaBricks;

  static constexpr float BLANKED_CELL_SENTINEL = -1e30f;

  static vtkSmartPointer<vtkAMRToBricksHelper> NewForInput(vtkDataObject* input);

  ///@{
  /**
   * Maximum AMR level traversed during cell collection. Nodes at this depth
   * are treated as leaves (coarser bricks, fewer cells, less memory).
   * 0 (default) = unlimited (full depth of the input).
   */
  vtkSetMacro(MaxTraversalDepth, unsigned int);
  vtkGetMacro(MaxTraversalDepth, unsigned int);
  ///@}

  // Returns the built structures by value. The member is moved out, which is
  // safe because BuildBricks() rebuilds BricksData from scratch on every call.
  vtkExaBricks BuildBricks();

protected:
  vtkAMRToBricksHelper();
  ~vtkAMRToBricksHelper() override;

  /**
   * input-specific: fill BricksData + BrickScalarMin/Max + MaxLevel.
   */
  virtual void CollectInput() = 0;

  /**
   * input-specific; default no-op (AMR patches are already bricks).
   */
  virtual void BuildBricksFromInput() {}

  virtual const char* GetInputTypeName() const = 0;

  /**
   * ABR build fragment: a brick's support box (half cell width beyond the
   * brick bounds) tagged with the brick ID, paper §3.2.3.
   */
  struct SupportFragment
  {
    float Min[3];
    float Max[3];
    unsigned int BrickID;
  };

  // Shared stages (input-agnostic), operating on BricksData.Bricks
  void ComputeGlobalBounds();
  void ComputeScalarRange();

  /**
   * Active Brick Regions (ABRs), paper §3.2. Each brick's *support*
   * (bounds grown by half a cell width, where its basis function is non-zero)
   * becomes a fragment; space is recursively split at fragment boundaries so
   * each ABR knows exactly which bricks influence it, plus a scalar range for
   * space skipping and the finest cell width for adaptive sampling.
   */
  void BuildABRs();
  void BuildABRsRecursive(
    std::vector<SupportFragment> fragments, const float regionMin[3], const float regionMax[3]);
  void CreateABRLeaf(const std::vector<SupportFragment>& fragments, const float regionMin[3],
    const float regionMax[3]);

  ///@{
  /**
   * BVH over bricks, paper §3.3. The paper traverses it with RTX;
   * WebGPU has no hardware ray tracing, so the WGSL compute shader walks this
   * BVH in software to find the brick containing each sample point.
   */
  void BuildBVH();
  int32_t BuildBVHRecursive(
    std::vector<uint32_t>& indices, size_t start, size_t end, std::atomic<uint32_t>& nodeCounter);
  ///@}

  vtkExaBricks BricksData;
  std::vector<float> BrickScalarMin;

  unsigned int MaxTraversalDepth = 0; // 0 = unlimited
  std::vector<float> BrickScalarMax;

  // Max brick width in cells/axis (see paper). Bigger bricks skip coarser.
  static constexpr unsigned int MAX_BRICK_WIDTH = 32;

  // Subdivide ABRs only while more fragments than this remain.
  static constexpr unsigned int MIN_ABR_FRAGMENTS = 8;

private:
  vtkAMRToBricksHelper(const vtkAMRToBricksHelper&) = delete;
  void operator=(const vtkAMRToBricksHelper&) = delete;
};

VTK_ABI_NAMESPACE_END

#endif
