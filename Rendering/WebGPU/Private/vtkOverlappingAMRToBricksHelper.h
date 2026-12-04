// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifndef vtkOverlappingAMRToBricksHelper_h
#define vtkOverlappingAMRToBricksHelper_h

#include "vtkAMRToBricksHelper.h"
#include "vtkObject.h"

VTK_ABI_NAMESPACE_BEGIN

class vtkOverlappingAMR;

/**
 * @class vtkOverlappingAMRToBricksHelper
 * @brief OverlappingAMR front-end of vtkAMRToBricksHelper (Wald et al.
 *        2021), the patch-based AMR model the paper originally targeted.
 *
 * Each patch is already a uniform same-level grid, i.e. a brick (§3.1) after
 * subdividing to MAX_BRICK_WIDTH, no k-d tree needed. Overlaps are resolved
 * by blanking coarse cells covered by finer levels (vtkAMRUtilities::
 * BlankCells), so only the finest level contributes. AMR carries no interface
 * data, so InterfaceData stays empty. ABR/BVH stages live in the base class.
 */
class vtkOverlappingAMRToBricksHelper : public vtkAMRToBricksHelper
{
public:
  static vtkOverlappingAMRToBricksHelper* New();
  vtkTypeMacro(vtkOverlappingAMRToBricksHelper, vtkAMRToBricksHelper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  virtual void SetOverlappingAMR(vtkOverlappingAMR* amr);
  vtkOverlappingAMR* GetOverlappingAMR() const { return this->AMR; }

protected:
  vtkOverlappingAMRToBricksHelper() = default;
  ~vtkOverlappingAMRToBricksHelper() override = default;

  // vtkAMRToBricksHelper interface
  void CollectInput() override;
  const char* GetInputTypeName() const override { return "AMR"; }

private:
  vtkOverlappingAMRToBricksHelper(const vtkOverlappingAMRToBricksHelper&) = delete;
  void operator=(const vtkOverlappingAMRToBricksHelper&) = delete;

  // each patch is already a brick; subdivide to MAX_BRICK_WIDTH.
  void CollectBricks();

  vtkOverlappingAMR* AMR;
};

VTK_ABI_NAMESPACE_END

#endif
