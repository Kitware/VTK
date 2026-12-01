// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkOpenGLImageProcessingPass.h"
#include "vtkCamera.h"
#include "vtkMath.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLFramebufferObject.h"
#include "vtkOpenGLRenderPass.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLState.h"
#include "vtkRenderState.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkTextureObject.h"
#include "vtk_glad.h"

#include <cassert>
#include <cmath>

VTK_ABI_NAMESPACE_BEGIN
// The render pass that a vtkOpenGLImageProcessingPass registers with the props: the mappers call
// the shader hooks of vtkOpenGLRenderPass objects only.
class vtkOpenGLImageProcessingPass::vtkShaderHooks : public vtkOpenGLRenderPass
{
public:
  static vtkShaderHooks* New();
  vtkTypeMacro(vtkShaderHooks, vtkOpenGLRenderPass);

  void Render(const vtkRenderState*) override {}

  bool PreReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    return !this->Owner ||
      this->Owner->PreReplaceShaderValues(
        vertexShader, geometryShader, fragmentShader, mapper, prop);
  }

  bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    return !this->Owner ||
      this->Owner->PostReplaceShaderValues(
        vertexShader, geometryShader, fragmentShader, mapper, prop);
  }

  bool SetShaderParameters(vtkShaderProgram* program, vtkAbstractMapper* mapper, vtkProp* prop,
    vtkOpenGLVertexArrayObject* VAO) override
  {
    return !this->Owner || this->Owner->SetShaderParameters(program, mapper, prop, VAO);
  }

  vtkMTimeType GetShaderStageMTime() override
  {
    return this->Owner ? this->Owner->GetShaderStageMTime() : 0;
  }

  using vtkOpenGLRenderPass::PostRenderProp;
  using vtkOpenGLRenderPass::PreRenderProp;

  // Not reference counted: the owner clears it when it is destroyed, since the props may still
  // hold this helper.
  vtkOpenGLImageProcessingPass* Owner = nullptr;
};
vtkStandardNewMacro(vtkOpenGLImageProcessingPass::vtkShaderHooks);

//------------------------------------------------------------------------------
vtkOpenGLImageProcessingPass::vtkOpenGLImageProcessingPass()
  : ShaderHooks(vtkShaderHooks::New())
{
  this->ShaderHooks->Owner = this;
}

//------------------------------------------------------------------------------
vtkOpenGLImageProcessingPass::~vtkOpenGLImageProcessingPass()
{
  this->ShaderHooks->Owner = nullptr;
  this->ShaderHooks->Delete();
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "ActiveDrawBuffers: " << this->GetActiveDrawBuffers() << endl;
}

//------------------------------------------------------------------------------
bool vtkOpenGLImageProcessingPass::PreReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLImageProcessingPass::PostReplaceShaderValues(
  std::string&, std::string&, std::string&, vtkAbstractMapper*, vtkProp*)
{
  return true;
}

//------------------------------------------------------------------------------
bool vtkOpenGLImageProcessingPass::SetShaderParameters(
  vtkShaderProgram*, vtkAbstractMapper*, vtkProp*, vtkOpenGLVertexArrayObject*)
{
  return true;
}

//------------------------------------------------------------------------------
vtkMTimeType vtkOpenGLImageProcessingPass::GetShaderStageMTime()
{
  return 0;
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::SetActiveDrawBuffers(unsigned int count)
{
  this->ShaderHooks->SetActiveDrawBuffers(count);
}

//------------------------------------------------------------------------------
unsigned int vtkOpenGLImageProcessingPass::GetActiveDrawBuffers()
{
  return this->ShaderHooks->GetActiveDrawBuffers();
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::PreRender(const vtkRenderState* s)
{
  assert("Render state valid." && s);
  size_t numProps = s->GetPropArrayCount();
  for (size_t i = 0; i < numProps; ++i)
  {
    this->PreRenderProp(s->GetPropArray()[i]);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::PreRenderProp(vtkProp* prop)
{
  this->ShaderHooks->PreRenderProp(prop);
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::PostRender(const vtkRenderState* s)
{
  assert("Render state valid." && s);
  size_t numProps = s->GetPropArrayCount();
  for (size_t i = 0; i < numProps; ++i)
  {
    this->PostRenderProp(s->GetPropArray()[i]);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::PostRenderProp(vtkProp* prop)
{
  this->ShaderHooks->PostRenderProp(prop);
}

//------------------------------------------------------------------------------
// Description:
// Render delegate with a image of different dimensions than the
// original one.
// \pre s_exists: s!=0
// \pre fbo_exists: fbo!=0
// \pre fbo_has_context: fbo->GetContext()!=0
// \pre target_exists: target!=0
// \pre target_has_context: target->GetContext()!=0
void vtkOpenGLImageProcessingPass::RenderDelegate(const vtkRenderState* states, int width,
  int height, int newWidth, int newHeight, vtkOpenGLFramebufferObject* fbo,
  vtkTextureObject* target)
{
  assert("pre: s_exists" && states != nullptr);
  assert("pre: fbo_exists" && fbo != nullptr);
  assert("pre: fbo_has_context" && fbo->GetContext() != nullptr);
  assert("pre: target_exists" && target != nullptr);
  assert("pre: target_has_context" && target->GetContext() != nullptr);

  vtkRenderer* renderer = states->GetRenderer();
  vtkRenderState delegateStates(renderer);
  delegateStates.SetPropArrayAndCount(states->GetPropArray(), states->GetPropArrayCount());

  // Adapt camera to new window size
  vtkCamera* savedCamera = renderer->GetActiveCamera();
  savedCamera->Register(this);
  vtkCamera* newCamera = vtkCamera::New();
  newCamera->DeepCopy(savedCamera);

  renderer->SetActiveCamera(newCamera);

  if (newCamera->GetParallelProjection())
  {
    newCamera->SetParallelScale(
      newCamera->GetParallelScale() * newHeight / static_cast<double>(height));
  }
  else
  {
    double largeDim;
    double smallDim;
    if (newCamera->GetUseHorizontalViewAngle())
    {
      largeDim = newWidth;
      smallDim = width;
    }
    else
    {
      largeDim = newHeight;
      smallDim = height;
    }
    double angle = vtkMath::RadiansFromDegrees(newCamera->GetViewAngle());

    angle = 2.0 * atan(tan(angle / 2.0) * largeDim / smallDim);

    newCamera->SetViewAngle(vtkMath::DegreesFromRadians(angle));
  }

  if (target->GetWidth() != static_cast<unsigned int>(newWidth) ||
    target->GetHeight() != static_cast<unsigned int>(newHeight))
  {
    target->Create2D(newWidth, newHeight, 4, VTK_UNSIGNED_CHAR, false);
  }

  delegateStates.SetFrameBuffer(fbo);
  fbo->Bind();
  fbo->AddColorAttachment(0, target);

  // because the same FBO can be used in another pass but with several color
  // buffers, force this pass to use 1, to avoid side effects from the
  // render of the previous frame.
  fbo->ActivateBuffer(0);

  fbo->AddDepthAttachment();
  fbo->StartNonOrtho(newWidth, newHeight);

  this->InitializeRenderTarget(target, states);

  vtkOpenGLState* ostate =
    vtkOpenGLRenderWindow::SafeDownCast(states->GetRenderer()->GetRenderWindow())->GetState();
  ostate->vtkglViewport(0, 0, newWidth, newHeight);
  ostate->vtkglScissor(0, 0, newWidth, newHeight);

  // 2. Delegate render in FBO
  ostate->vtkglEnable(GL_DEPTH_TEST);
  this->DelegatePass->Render(&delegateStates);
  this->NumberOfRenderedProps += this->DelegatePass->GetNumberOfRenderedProps();

  newCamera->Delete();
  renderer->SetActiveCamera(savedCamera);
  savedCamera->UnRegister(this);
}

//------------------------------------------------------------------------------
void vtkOpenGLImageProcessingPass::InitializeRenderTarget(
  vtkTextureObject* textureTarget, const vtkRenderState* states)
{
  vtkRenderer* renderer = states->GetRenderer();
  vtkOpenGLRenderWindow* renderWindow =
    vtkOpenGLRenderWindow::SafeDownCast(renderer->GetRenderWindow());
  vtkOpenGLState* ostate = renderWindow->GetState();

  // We want to preserve the color buffer, thus copying the existing data from the render window
  // frame in the target color texture.
  vtkOpenGLRenderer* glRen = vtkOpenGLRenderer::SafeDownCast(renderer);
  if (glRen->GetPreserveColorBuffer())
  {
    ostate->PushReadFramebufferBinding();
    renderWindow->GetRenderFramebuffer()->Bind(vtkOpenGLFramebufferObject::GetReadMode());
    renderWindow->GetRenderFramebuffer()->ActivateReadBuffer(0);

    // The size of the render framebuffer, not GetSize(): some platforms query the live OS
    // window there, which can disagree with the framebuffer between a resize and the next
    // render start.
    int* renderFramebufferSize = renderWindow->GetRenderFramebuffer()->GetLastSize();
    int renderWindowWidth = renderFramebufferSize[0];
    int renderWindowHeight = renderFramebufferSize[1];
    int targetWidth = textureTarget->GetWidth();
    int targetHeight = textureTarget->GetHeight();

    // Blitting out of a multisampled framebuffer is only defined when the source and
    // destination rectangles match and the formats are identical. The target texture is
    // often larger than the render window (passes pad it by their kernel radius) or has a
    // float format, so resolve the render framebuffer first and copy from the resolved one.
    if (renderWindow->GetBufferNeedsResolving())
    {
      vtkOpenGLFramebufferObject* resolveFramebuffer = renderWindow->GetResolveFramebuffer();
      resolveFramebuffer->Resize(renderWindowWidth, renderWindowHeight);
      ostate->PushDrawFramebufferBinding();
      resolveFramebuffer->Bind(vtkOpenGLFramebufferObject::GetDrawMode());
      {
        // the resolve must cover the whole framebuffer, and blits are clipped by an
        // enabled scissor test
        vtkOpenGLState::ScopedglEnableDisable stsaver(ostate, GL_SCISSOR_TEST);
        ostate->vtkglDisable(GL_SCISSOR_TEST);
        ostate->vtkglBlitFramebuffer(0, 0, renderWindowWidth, renderWindowHeight, 0, 0,
          renderWindowWidth, renderWindowHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      }
      ostate->PopDrawFramebufferBinding();
      resolveFramebuffer->Bind(vtkOpenGLFramebufferObject::GetReadMode());
      resolveFramebuffer->ActivateReadBuffer(0);
    }

    ostate->vtkglBlitFramebuffer(0, 0, renderWindowWidth, renderWindowHeight, 0, 0, targetWidth,
      targetHeight, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    ostate->PopReadFramebufferBinding();
  }
}
VTK_ABI_NAMESPACE_END
