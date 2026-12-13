// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUShadowMapPass.h"

#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRenderState.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShadowMapBakerPass.h"

#include <cassert>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkWebGPUShadowMapPass);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkWebGPUShadowMapPass::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "WebGPU", nullptr);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
vtkWebGPUShadowMapPass::vtkWebGPUShadowMapPass()
{
  // The baker of this backend, whatever the object factory prefers.
  vtkNew<vtkWebGPUShadowMapBakerPass> baker;
  this->SetShadowMapBakerPass(baker);
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMapPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
void vtkWebGPUShadowMapPass::Render(const vtkRenderState* s)
{
  assert("pre: s_exists" && s != nullptr);
  this->NumberOfRenderedProps = 0;
  auto* renderer = vtkWebGPURenderer::SafeDownCast(s->GetRenderer());
  if (renderer == nullptr && !this->WarnedAboutRenderer)
  {
    vtkWarningMacro(<< "No shadows are drawn: vtkWebGPUShadowMapPass needs a vtkWebGPURenderer. "
                       "Create the pass with vtkShadowMapPass::New() to get the one of the "
                       "rendering backend in use.");
    this->WarnedAboutRenderer = true;
  }
  if (renderer != nullptr &&
    renderer->GetRenderStage() == vtkWebGPURenderer::RenderStageEnum::ConfiguringPasses)
  {
    // The renderer draws the maps before it records the commands of the frame.
    const unsigned int resolution =
      this->ShadowMapBakerPass ? this->ShadowMapBakerPass->GetResolution() : 1024;
    renderer->RequestShadowMaps(static_cast<int>(resolution));
  }
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->Render(s);
    this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();
  }
  else
  {
    vtkWarningMacro(<< " no delegate.");
  }
}
VTK_ABI_NAMESPACE_END
