// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkSSAAPass.h"
#include "vtkObjectFactory.h"

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkSSAAPass);

vtkCxxSetSmartPointerMacro(vtkSSAAPass, DelegatePass, vtkRenderPass);

//------------------------------------------------------------------------------
vtkSSAAPass::vtkSSAAPass() = default;

//------------------------------------------------------------------------------
vtkSSAAPass::~vtkSSAAPass() = default;

//------------------------------------------------------------------------------
void vtkSSAAPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "DelegatePass:";
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->PrintSelf(os, indent);
  }
  else
  {
    os << "(none)" << endl;
  }
}

//------------------------------------------------------------------------------
void vtkSSAAPass::Render(const vtkRenderState*)
{
  // VTK_DEPRECATED_IN_9_8_0 Remove this warning and WarnedAboutMissingImplementation. It helps
  // subclasses written for VTK 9.7 find the class of the backend to derive from.
  if (!this->WarnedAboutMissingImplementation)
  {
    vtkWarningMacro(<< "Nothing is rendered: the rendering backends implement vtkSSAAPass. "
                       "Create it with vtkSSAAPass::New(), and derive subclasses from the "
                       "class of a backend, such as vtkOpenGLSSAAPass or "
                       "vtkWebGPUSSAAPass.");
    this->WarnedAboutMissingImplementation = true;
  }
}

//------------------------------------------------------------------------------
// Description:
// Release graphics resources and ask components to release their own
// resources.
// \pre w_exists: w!=0
void vtkSSAAPass::ReleaseGraphicsResources(vtkWindow* w)
{
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->ReleaseGraphicsResources(w);
  }
}
VTK_ABI_NAMESPACE_END
