// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkShadowMapBakerPass.h"

#include "vtkCameraPass.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkInformationKeyLookup.h"
#include "vtkInformationObjectBaseVectorKey.h"
#include "vtkLight.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkProp.h"
#include "vtkRenderPassCollection.h"
#include "vtkSequencePass.h"

#include <cassert>

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkShadowMapBakerPass);
vtkCxxSetSmartPointerMacro(vtkShadowMapBakerPass, DelegatePass, vtkRenderPass);
vtkCxxSetSmartPointerMacro(vtkShadowMapBakerPass, CompositeZPass, vtkRenderPass);

//------------------------------------------------------------------------------
vtkInformationIntegerKey* vtkShadowMapBakerPass::OCCLUDER()
{
  return vtkProp::SHADOW_OCCLUDER();
}

//------------------------------------------------------------------------------
vtkInformationIntegerKey* vtkShadowMapBakerPass::CAST_SHADOWS()
{
  return vtkLight::CAST_SHADOWS();
}

//------------------------------------------------------------------------------
vtkShadowMapBakerPass::vtkShadowMapBakerPass()
{
  vtkNew<vtkCameraPass> camP;
  vtkNew<vtkSequencePass> seqP;
  vtkNew<vtkLightsPass> lightP;
  vtkNew<vtkOpaquePass> opaqueP;
  camP->SetDelegatePass(seqP);
  vtkNew<vtkRenderPassCollection> rpc;
  rpc->AddItem(lightP);
  rpc->AddItem(opaqueP);
  seqP->SetPasses(rpc);
  this->SetDelegatePass(camP);
}

//------------------------------------------------------------------------------
vtkShadowMapBakerPass::~vtkShadowMapBakerPass() = default;

//------------------------------------------------------------------------------
void vtkShadowMapBakerPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "DelegatePass: ";
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->PrintSelf(os, indent);
  }
  else
  {
    os << "(none)" << endl;
  }

  os << indent << "CompositeZPass: ";
  if (this->CompositeZPass != nullptr)
  {
    this->CompositeZPass->PrintSelf(os, indent);
  }
  else
  {
    os << "(none)" << endl;
  }

  os << indent << "Resolution: " << this->Resolution << endl;
  os << indent << "ExponentialConstant: " << this->ExponentialConstant << endl;
}

//------------------------------------------------------------------------------
void vtkShadowMapBakerPass::Render(const vtkRenderState*)
{
  // VTK_DEPRECATED_IN_9_8_0 Remove this warning and WarnedAboutMissingImplementation. It helps
  // subclasses written for VTK 9.7 find the class of the backend to derive from.
  if (!this->WarnedAboutMissingImplementation)
  {
    vtkWarningMacro(<< "Nothing is rendered: the rendering backends implement "
                       "vtkShadowMapBakerPass. Create it with vtkShadowMapBakerPass::New(), and "
                       "derive subclasses from the class of a backend, such as "
                       "vtkOpenGLShadowMapBakerPass or vtkWebGPUShadowMapBakerPass.");
    this->WarnedAboutMissingImplementation = true;
  }
}

//------------------------------------------------------------------------------
void vtkShadowMapBakerPass::ReleaseGraphicsResources(vtkWindow* w)
{
  assert("pre: w_exists" && w != nullptr);
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->ReleaseGraphicsResources(w);
  }
  if (this->CompositeZPass != nullptr)
  {
    this->CompositeZPass->ReleaseGraphicsResources(w);
  }
}

//------------------------------------------------------------------------------
bool vtkShadowMapBakerPass::GetHasShadows()
{
  return this->HasShadows;
}

//------------------------------------------------------------------------------
bool vtkShadowMapBakerPass::LightCreatesShadow(vtkLight* l)
{
  assert("pre: l_exists" && l != nullptr);

  if (!l->GetSwitch())
  {
    return false;
  }

  vtkInformation* keys = l->GetInformation();
  if (keys && keys->Has(vtkShadowMapBakerPass::CAST_SHADOWS()))
  {
    return keys->Get(vtkShadowMapBakerPass::CAST_SHADOWS()) != 0;
  }

  return !l->LightTypeIsHeadlight() && (!l->GetPositional() || l->GetConeAngle() < 90.0);
}
//------------------------------------------------------------------------------
bool vtkShadowMapBakerPass::PreReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkShadowMapBakerPass::PostReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkShadowMapBakerPass::SetShaderParameters(
  vtkShaderProgram*, vtkAbstractMapper*, vtkProp*, vtkOpenGLVertexArrayObject*)
{
  return true;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkShadowMapBakerPass::GetShaderStageMTime()
{
  return 0;
}

//------------------------------------------------------------------------------
void vtkShadowMapBakerPass::SetActiveDrawBuffers(unsigned int) {}

//------------------------------------------------------------------------------
unsigned int vtkShadowMapBakerPass::GetActiveDrawBuffers()
{
  return 0;
}
//------------------------------------------------------------------------------
vtkInformationObjectBaseVectorKey* vtkShadowMapBakerPass::RenderPasses()
{
  // The key belongs to RenderingOpenGL2, which this module cannot depend on.
  return static_cast<vtkInformationObjectBaseVectorKey*>(
    vtkInformationKeyLookup::Find("RenderPasses", "vtkOpenGLRenderPass"));
}
VTK_ABI_NAMESPACE_END
