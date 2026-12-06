// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUEdgeFlags_h
#define vtkWebGPUEdgeFlags_h

#include "vtkDataSetAttributes.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkUnsignedCharArray.h"

VTK_ABI_NAMESPACE_BEGIN
// Edge flags mark the directed polygon edge starting at each point. Ignore invalid
// attributes, as the OpenGL mapper does, and leave ordinary lines unaffected.
inline vtkUnsignedCharArray* vtkWebGPUGetEdgeFlags(vtkPolyData* mesh)
{
  auto* flags = vtkUnsignedCharArray::SafeDownCast(
    mesh->GetPointData()->GetAttribute(vtkDataSetAttributes::EDGEFLAG));
  return flags && flags->GetNumberOfComponents() == 1 &&
      flags->GetNumberOfTuples() >= mesh->GetNumberOfPoints()
    ? flags
    : nullptr;
}
VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUEdgeFlags.h
