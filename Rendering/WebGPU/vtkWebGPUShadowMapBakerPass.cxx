// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUShadowMapBakerPass.h"

#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkWebGPURenderer.h"

#include <cassert>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkWebGPUShadowMapBakerPass);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUShadowMapBakerPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMapBakerPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMapBakerPass::Render(const vtkRenderState* s)
{
  assert("pre: s_exists" && s != nullptr);
  this->NumberOfRenderedProps = 0;
  auto* renderer = vtkWebGPURenderer::SafeDownCast(s->GetRenderer());
  if (renderer == nullptr)
  {
    this->HasShadows = false;
    if (!this->WarnedAboutRenderer)
    {
      vtkWarningMacro(<< "Nothing is baked: vtkWebGPUShadowMapBakerPass needs a "
                         "vtkWebGPURenderer. Create the pass with vtkShadowMapBakerPass::New() to "
                         "get the one of the rendering backend in use.");
      this->WarnedAboutRenderer = true;
    }
    return;
  }
  if (this->CompositeZPass != nullptr && !this->WarnedAboutCompositeZPass)
  {
    vtkWarningMacro(<< "The WebGPU backend does not composite shadow maps: the CompositeZPass "
                       "is not used.");
    this->WarnedAboutCompositeZPass = true;
  }
  if (renderer->GetRenderStage() == vtkWebGPURenderer::RenderStageEnum::ConfiguringPasses)
  {
    renderer->RequestShadowMaps(static_cast<int>(this->Resolution));
  }
  else
  {
    this->HasShadows = renderer->HasShadows();
  }
}
VTK_ABI_NAMESPACE_END
