// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// vtkShadowMapPass and vtkShadowMapBakerPass were vtkOpenGLRenderPass subclasses. Checks that a
// subclass of their OpenGL implementations still customizes the shaders through the hooks of
// vtkOpenGLRenderPass: the mappers call them, and a new shader stage time rebuilds the shaders.
// Also checks that the deprecated hooks, draw buffers and accessors of the RenderingCore classes
// reach the OpenGL implementation.

// The deprecated API of the RenderingCore classes is under test.
#define VTK_DEPRECATION_LEVEL 0

#include "vtkActor.h"
#include "vtkCallbackCommand.h"
#include "vtkCameraPass.h"
#include "vtkCommand.h"
#include "vtkCubeSource.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLRenderPass.h"
#include "vtkOpenGLShadowMapBakerPass.h"
#include "vtkOpenGLShadowMapPass.h"
#include "vtkPlaneSource.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"
#include "vtkShadowMapPass.h"

#include <string>

#include <cstdlib>
#include <iostream>

namespace
{
class CountingShadowMapPass : public vtkOpenGLShadowMapPass
{
public:
  static CountingShadowMapPass* New();
  vtkTypeMacro(CountingShadowMapPass, vtkOpenGLShadowMapPass);

  bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    ++this->PostReplaceCalls;
    return this->Superclass::PostReplaceShaderValues(
      vertexShader, geometryShader, fragmentShader, mapper, prop);
  }
  vtkMTimeType GetShaderStageMTime() override { return this->StageTime.GetMTime(); }
  void SetActiveDrawBuffers(unsigned int count) override
  {
    ++this->DrawBufferCalls;
    this->Superclass::SetActiveDrawBuffers(count);
  }
  unsigned int GetActiveDrawBuffers() override { return this->Superclass::GetActiveDrawBuffers(); }

  int PostReplaceCalls = 0;
  int DrawBufferCalls = 0;
  vtkTimeStamp StageTime;
};
vtkStandardNewMacro(CountingShadowMapPass);

class CountingShadowMapBakerPass : public vtkOpenGLShadowMapBakerPass
{
public:
  static CountingShadowMapBakerPass* New();
  vtkTypeMacro(CountingShadowMapBakerPass, vtkOpenGLShadowMapBakerPass);

  bool PostReplaceShaderValues(std::string& vertexShader, std::string& geometryShader,
    std::string& fragmentShader, vtkAbstractMapper* mapper, vtkProp* prop) override
  {
    ++this->PostReplaceCalls;
    return this->Superclass::PostReplaceShaderValues(
      vertexShader, geometryShader, fragmentShader, mapper, prop);
  }

  int PostReplaceCalls = 0;
};
vtkStandardNewMacro(CountingShadowMapBakerPass);
}

int TestOpenGLShadowMapPassSubclass(int, char*[])
{
  vtkNew<vtkPlaneSource> plane;
  plane->SetOrigin(-2.0, -2.0, 0.0);
  plane->SetPoint1(2.0, -2.0, 0.0);
  plane->SetPoint2(-2.0, 2.0, 0.0);
  vtkNew<vtkPolyDataMapper> planeMapper;
  planeMapper->SetInputConnection(plane->GetOutputPort());
  vtkNew<vtkActor> ground;
  ground->SetMapper(planeMapper);
  vtkNew<vtkCubeSource> cubeSource;
  cubeSource->SetCenter(0.0, 0.0, 1.0);
  vtkNew<vtkPolyDataMapper> cubeMapper;
  cubeMapper->SetInputConnection(cubeSource->GetOutputPort());
  vtkNew<vtkActor> cube;
  cube->SetMapper(cubeMapper);
  vtkNew<vtkLight> light;
  light->SetPosition(1.0, 0.0, 2.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(ground);
  renderer->AddActor(cube);
  renderer->AddLight(light);
  vtkNew<vtkRenderWindow> window;
  window->SetSize(100, 100);
  window->AddRenderer(renderer);

  vtkNew<CountingShadowMapPass> shadows;
  vtkNew<CountingShadowMapBakerPass> baker;
  shadows->SetShadowMapBakerPass(baker);
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(baker);
  passes->AddItem(shadows);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> camera;
  camera->SetDelegatePass(sequence);
  renderer->SetPass(camera);
  renderer->ResetCamera();
  window->Render();

  bool success = true;
  if (shadows->PostReplaceCalls == 0 || baker->PostReplaceCalls == 0)
  {
    std::cerr << "The mappers did not call the PostReplaceShaderValues() of the subclasses: "
              << shadows->PostReplaceCalls << " and " << baker->PostReplaceCalls << " calls.\n";
    success = false;
  }
  const int calls = shadows->PostReplaceCalls;
  window->Render();
  if (shadows->PostReplaceCalls != calls)
  {
    std::cerr << "The shaders were rebuilt although nothing changed.\n";
    success = false;
  }
  shadows->StageTime.Modified();
  window->Render();
  if (shadows->PostReplaceCalls == calls)
  {
    std::cerr << "A new shader stage time did not rebuild the shaders.\n";
    success = false;
  }

  // Through the RenderingCore classes, as code written when they were vtkOpenGLRenderPass
  // subclasses calls them.
  vtkShadowMapPass* corePass = shadows;
  vtkShadowMapBakerPass* coreBaker = baker;
  corePass->SetActiveDrawBuffers(3);
  coreBaker->SetActiveDrawBuffers(2);
  if (shadows->DrawBufferCalls != 1 || corePass->GetActiveDrawBuffers() != 3 ||
    coreBaker->GetActiveDrawBuffers() != 2)
  {
    std::cerr << "The draw buffers of the RenderingCore classes do not reach the OpenGL ones.\n";
    success = false;
  }
  if (corePass->GetShaderStageMTime() != shadows->StageTime.GetMTime() ||
    corePass->GetFragmentDeclaration() != shadows->GetFragmentDeclaration() ||
    corePass->GetFragmentDeclaration().empty() || corePass->ShadowMapTransforms().empty())
  {
    std::cerr << "The deprecated accessors of vtkShadowMapPass do not reach the OpenGL pass.\n";
    success = false;
  }
  // Changing the draw buffers modifies the pass once, as vtkSetMacro did.
  int modifiedEvents = 0;
  vtkNew<vtkCallbackCommand> counter;
  counter->SetClientData(&modifiedEvents);
  counter->SetCallback(
    [](vtkObject*, unsigned long, void* count, void*) { ++*static_cast<int*>(count); });
  shadows->AddObserver(vtkCommand::ModifiedEvent, counter);
  const vtkMTimeType before = shadows->GetMTime();
  shadows->SetActiveDrawBuffers(5);
  shadows->SetActiveDrawBuffers(5);
  if (modifiedEvents != 1 || shadows->GetMTime() <= before)
  {
    std::cerr << "Setting the draw buffers twice modified the pass " << modifiedEvents
              << " times, expected once.\n";
    success = false;
  }
  if (vtkShadowMapPass::RenderPasses() != vtkOpenGLRenderPass::RenderPasses() ||
    vtkShadowMapBakerPass::RenderPasses() != vtkOpenGLRenderPass::RenderPasses())
  {
    std::cerr << "The deprecated RenderPasses() keys are not the vtkOpenGLRenderPass one.\n";
    success = false;
  }

  std::string vertexShader, geometryShader, fragmentShader;
  const int postReplaceCalls = shadows->PostReplaceCalls;
  corePass->PostReplaceShaderValues(vertexShader, geometryShader, fragmentShader, nullptr, ground);
  if (shadows->PostReplaceCalls != postReplaceCalls + 1)
  {
    std::cerr << "The deprecated hooks of vtkShadowMapPass do not reach the OpenGL pass.\n";
    success = false;
  }

  renderer->SetPass(nullptr);
  shadows->ReleaseGraphicsResources(window);
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
