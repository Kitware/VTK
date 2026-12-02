// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariTexture.h"

#include "Private/vtkAnariOverlayAdapter.h"
#include "vtkAnariRenderWindow.h"
#include "vtkObjectFactory.h"
#include "vtkRenderer.h"

VTK_ABI_NAMESPACE_BEGIN

vtkStandardNewMacro(vtkAnariTexture);

//------------------------------------------------------------------------------
void vtkAnariTexture::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkAnariTexture::CreateOverrideAttributes()
{
  // Selected exactly when the window is.
  return vtkAnariRenderWindow::CreateOverrideAttributes();
}

//------------------------------------------------------------------------------
void vtkAnariTexture::Load(vtkRenderer* renderer)
{
  if (auto* window = vtkAnariRenderWindow::SafeDownCast(renderer->GetRenderWindow()))
  {
    window->GetOverlayAdapter()->BindTexture(this);
  }
}

//------------------------------------------------------------------------------
void vtkAnariTexture::PostRender(vtkRenderer* renderer)
{
  auto* window = vtkAnariRenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window && window->GetOverlayAdapter()->GetBoundTexture() == this)
  {
    window->GetOverlayAdapter()->BindTexture(nullptr);
  }
}

VTK_ABI_NAMESPACE_END
