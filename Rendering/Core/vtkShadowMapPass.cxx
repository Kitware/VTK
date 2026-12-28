// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkShadowMapPass.h"

#include "vtkInformationIntegerKey.h"
#include "vtkInformationKeyLookup.h"
#include "vtkInformationObjectBaseKey.h"
#include "vtkInformationObjectBaseVectorKey.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkProp.h"
#include "vtkRenderPassCollection.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"

#include <cassert>

VTK_ABI_NAMESPACE_BEGIN
vtkObjectFactoryNewMacro(vtkShadowMapPass);
vtkCxxSetObjectMacro(vtkShadowMapPass, ShadowMapBakerPass, vtkShadowMapBakerPass);
vtkCxxSetObjectMacro(vtkShadowMapPass, DelegatePass, vtkRenderPass);

vtkInformationKeyMacro(vtkShadowMapPass, ShadowMapPass, ObjectBase);

// vtkProp::SHADOW_RECEIVER() returns this key, which keeps the name and the location that a saved
// state finds it by.
vtkInformationKeyMacro(vtkShadowMapPass, RECEIVER, Integer);

//------------------------------------------------------------------------------
vtkShadowMapPass::vtkShadowMapPass()
{
  vtkNew<vtkSequencePass> seqP;
  vtkNew<vtkLightsPass> lightP;
  vtkNew<vtkOpaquePass> opaqueP;
  vtkNew<vtkRenderPassCollection> rpc;
  rpc->AddItem(lightP);
  rpc->AddItem(opaqueP);
  seqP->SetPasses(rpc);
  this->SetDelegatePass(seqP);

  // The baker of the rendering backend, through the object factory.
  vtkShadowMapBakerPass* baker = vtkShadowMapBakerPass::New();
  this->SetShadowMapBakerPass(baker);
  baker->Delete();
}

//------------------------------------------------------------------------------
vtkShadowMapPass::~vtkShadowMapPass()
{
  this->SetShadowMapBakerPass(nullptr);
  this->SetDelegatePass(nullptr);
}

//------------------------------------------------------------------------------
void vtkShadowMapPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "ShadowMapBakerPass: ";
  if (this->ShadowMapBakerPass != nullptr)
  {
    this->ShadowMapBakerPass->PrintSelf(os, indent);
  }
  else
  {
    os << "(none)" << endl;
  }
  os << indent << "DelegatePass: ";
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
void vtkShadowMapPass::Render(const vtkRenderState*)
{
  // VTK_DEPRECATED_IN_9_8_0 Remove this warning and WarnedAboutMissingImplementation. It helps
  // subclasses written for VTK 9.7 find the class of the backend to derive from.
  if (!this->WarnedAboutMissingImplementation)
  {
    vtkWarningMacro(<< "Nothing is rendered: the rendering backends implement vtkShadowMapPass. "
                       "Create it with vtkShadowMapPass::New(), and derive subclasses from the "
                       "class of a backend, such as vtkOpenGLShadowMapPass or "
                       "vtkWebGPUShadowMapPass.");
    this->WarnedAboutMissingImplementation = true;
  }
}

//------------------------------------------------------------------------------
std::vector<double> vtkShadowMapPass::ShadowMapTransforms()
{
  return {};
}

//------------------------------------------------------------------------------
std::vector<int> vtkShadowMapPass::GetShadowMapTextureUnits()
{
  return {};
}

//------------------------------------------------------------------------------
std::string vtkShadowMapPass::GetFragmentDeclaration()
{
  return {};
}

//------------------------------------------------------------------------------
std::string vtkShadowMapPass::GetFragmentImplementation()
{
  return {};
}

//------------------------------------------------------------------------------
void vtkShadowMapPass::ReleaseGraphicsResources(vtkWindow* w)
{
  assert("pre: w_exists" && w != nullptr);
  if (this->ShadowMapBakerPass != nullptr)
  {
    this->ShadowMapBakerPass->ReleaseGraphicsResources(w);
  }
  if (this->DelegatePass != nullptr)
  {
    this->DelegatePass->ReleaseGraphicsResources(w);
  }
}
//------------------------------------------------------------------------------
bool vtkShadowMapPass::PreReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkShadowMapPass::PostReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkShadowMapPass::SetShaderParameters(
  vtkShaderProgram*, vtkAbstractMapper*, vtkProp*, vtkOpenGLVertexArrayObject*)
{
  return true;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkShadowMapPass::GetShaderStageMTime()
{
  return 0;
}

//------------------------------------------------------------------------------
void vtkShadowMapPass::SetActiveDrawBuffers(unsigned int) {}

//------------------------------------------------------------------------------
unsigned int vtkShadowMapPass::GetActiveDrawBuffers()
{
  return 0;
}
//------------------------------------------------------------------------------
vtkInformationObjectBaseVectorKey* vtkShadowMapPass::RenderPasses()
{
  // The key belongs to RenderingOpenGL2, which this module cannot depend on.
  return static_cast<vtkInformationObjectBaseVectorKey*>(
    vtkInformationKeyLookup::Find("RenderPasses", "vtkOpenGLRenderPass"));
}
VTK_ABI_NAMESPACE_END
