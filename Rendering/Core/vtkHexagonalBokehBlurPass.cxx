// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-FileCopyrightText: Copyright 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkHexagonalBokehBlurPass.h"
#include "vtkObjectFactory.h"

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkHexagonalBokehBlurPass);

//------------------------------------------------------------------------------
void vtkHexagonalBokehBlurPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "CircleOfConfusionRadius: " << this->CircleOfConfusionRadius << endl;
}
VTK_ABI_NAMESPACE_END
