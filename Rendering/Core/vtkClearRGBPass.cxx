// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkClearRGBPass.h"
#include "vtkObjectFactory.h"

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkClearRGBPass);

//------------------------------------------------------------------------------
vtkClearRGBPass::vtkClearRGBPass()
{
  this->Background[0] = 0;
  this->Background[1] = 0;
  this->Background[2] = 0;
}

//------------------------------------------------------------------------------
vtkClearRGBPass::~vtkClearRGBPass() = default;

//------------------------------------------------------------------------------
void vtkClearRGBPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "Background:" << this->Background[0] << "," << this->Background[1] << ","
     << this->Background[2] << endl;
}

//------------------------------------------------------------------------------
void vtkClearRGBPass::Render(const vtkRenderState*)
{
  // VTK_DEPRECATED_IN_9_8_0 Remove this warning and WarnedAboutMissingImplementation. It helps
  // subclasses written for VTK 9.7 find the class of the backend to derive from.
  if (!this->WarnedAboutMissingImplementation)
  {
    vtkWarningMacro(
      << "Nothing is rendered: the rendering backends implement vtkClearRGBPass. "
         "Create it with vtkClearRGBPass::New(), and derive subclasses from the "
         "class of a backend, such as vtkOpenGLClearRGBPass or vtkWebGPUClearRGBPass.");
    this->WarnedAboutMissingImplementation = true;
  }
}
VTK_ABI_NAMESPACE_END
