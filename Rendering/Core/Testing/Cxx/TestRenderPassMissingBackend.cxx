// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// The rendering backends implement vtkCameraPass, vtkClearRGBPass, vtkSSAOPass, vtkToneMappingPass,
// vtkShadowMapPass and vtkShadowMapBakerPass. Checks that the passes created through the object
// factory render without warning, and that a subclass deriving from a core class directly warns
// once that it renders nothing.

#include "vtkActor.h"
#include "vtkCameraPass.h"
#include "vtkClearRGBPass.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpaquePass.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderState.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAOPass.h"
#include "vtkSequencePass.h"
#include "vtkShadowMapBakerPass.h"
#include "vtkShadowMapPass.h"
#include "vtkSphereSource.h"
#include "vtkTestErrorObserver.h"
#include "vtkToneMappingPass.h"

#include <cstring>
#include <iostream>
#include <string>

namespace
{
class DirectCameraPass : public vtkCameraPass
{
public:
  static DirectCameraPass* New();
  vtkTypeMacro(DirectCameraPass, vtkCameraPass);
};
vtkStandardNewMacro(DirectCameraPass);

class DirectClearRGBPass : public vtkClearRGBPass
{
public:
  static DirectClearRGBPass* New();
  vtkTypeMacro(DirectClearRGBPass, vtkClearRGBPass);
};
vtkStandardNewMacro(DirectClearRGBPass);

class DirectShadowMapBakerPass : public vtkShadowMapBakerPass
{
public:
  static DirectShadowMapBakerPass* New();
  vtkTypeMacro(DirectShadowMapBakerPass, vtkShadowMapBakerPass);
};
vtkStandardNewMacro(DirectShadowMapBakerPass);

class DirectShadowMapPass : public vtkShadowMapPass
{
public:
  static DirectShadowMapPass* New();
  vtkTypeMacro(DirectShadowMapPass, vtkShadowMapPass);
};
vtkStandardNewMacro(DirectShadowMapPass);

class DirectToneMappingPass : public vtkToneMappingPass
{
public:
  static DirectToneMappingPass* New();
  vtkTypeMacro(DirectToneMappingPass, vtkToneMappingPass);
};
vtkStandardNewMacro(DirectToneMappingPass);

class DirectSSAOPass : public vtkSSAOPass
{
public:
  static DirectSSAOPass* New();
  vtkTypeMacro(DirectSSAOPass, vtkSSAOPass);
};
vtkStandardNewMacro(DirectSSAOPass);

// The object factory must return the implementation of the backend, not the core class.
bool IsBackendImplementation(vtkRenderPass* pass, const char* coreClass)
{
  if (std::strcmp(pass->GetClassName(), coreClass) == 0)
  {
    std::cerr << "The object factory returned " << coreClass
              << " rather than the implementation of a rendering backend.\n";
    return false;
  }
  return true;
}

bool HasNoWarning(vtkTest::ErrorObserver* observer, const char* coreClass)
{
  if (observer->GetNumberOfWarnings() != 0)
  {
    std::cerr << "The " << coreClass
              << " of the backend warned while rendering: " << observer->GetWarningMessage()
              << "\n";
    return false;
  }
  return true;
}

// Renders a pass that derives from the core class twice, and expects one warning that names the
// backend classes to derive from.
// VTK_DEPRECATED_IN_9_8_0 Remove with the warning in the Render() of the core classes.
template <class PassT>
bool WarnsOnce(vtkRenderer* renderer, const char* coreClass, const std::string& backendClass)
{
  vtkNew<PassT> pass;
  vtkNew<vtkTest::ErrorObserver> observer;
  pass->AddObserver(vtkCommand::WarningEvent, observer);
  vtkRenderState state(renderer);
  pass->Render(&state);
  pass->Render(&state);
  if (observer->GetNumberOfWarnings() != 1)
  {
    std::cerr << "A direct subclass of " << coreClass << " warned "
              << observer->GetNumberOfWarnings() << " times over two frames, expected once.\n";
    return false;
  }
  if (!observer->HasWarningMessage(backendClass))
  {
    std::cerr << "The warning of " << coreClass << " does not name " << backendClass << ".\n";
    return false;
  }
  return true;
}
}

int TestRenderPassMissingBackend(int, char*[])
{
  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(100, 100);
  renderWindow->AddRenderer(renderer);

  vtkNew<vtkClearRGBPass> clear;
  clear->SetBackground(0.2, 0.3, 0.4);
  vtkNew<vtkLightsPass> lights;
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(clear);
  passes->AddItem(lights);
  passes->AddItem(opaque);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> camera;
  camera->SetDelegatePass(sequence);
  vtkNew<vtkSSAOPass> ssao;
  ssao->SetDelegatePass(camera);
  vtkNew<vtkToneMappingPass> toneMapping;
  toneMapping->SetDelegatePass(ssao);
  renderer->SetPass(toneMapping);

  vtkNew<vtkTest::ErrorObserver> clearObserver;
  vtkNew<vtkTest::ErrorObserver> cameraObserver;
  vtkNew<vtkTest::ErrorObserver> ssaoObserver;
  vtkNew<vtkTest::ErrorObserver> toneMappingObserver;
  clear->AddObserver(vtkCommand::WarningEvent, clearObserver);
  camera->AddObserver(vtkCommand::WarningEvent, cameraObserver);
  ssao->AddObserver(vtkCommand::WarningEvent, ssaoObserver);
  toneMapping->AddObserver(vtkCommand::WarningEvent, toneMappingObserver);
  renderWindow->Render();

  // A shadow map pass and its baker render without warning too.
  vtkNew<vtkShadowMapPass> shadows;
  vtkNew<vtkTest::ErrorObserver> shadowsObserver;
  vtkNew<vtkTest::ErrorObserver> bakerObserver;
  shadows->AddObserver(vtkCommand::WarningEvent, shadowsObserver);
  shadows->GetShadowMapBakerPass()->AddObserver(vtkCommand::WarningEvent, bakerObserver);
  vtkNew<vtkRenderPassCollection> shadowPasses;
  shadowPasses->AddItem(shadows->GetShadowMapBakerPass());
  shadowPasses->AddItem(shadows);
  vtkNew<vtkSequencePass> shadowSequence;
  shadowSequence->SetPasses(shadowPasses);
  vtkNew<vtkCameraPass> shadowCamera;
  shadowCamera->SetDelegatePass(shadowSequence);
  renderer->SetPass(shadowCamera);
  renderWindow->Render();
  renderer->SetPass(toneMapping);

  bool success = IsBackendImplementation(clear, "vtkClearRGBPass");
  success &= IsBackendImplementation(shadows, "vtkShadowMapPass");
  success &= IsBackendImplementation(shadows->GetShadowMapBakerPass(), "vtkShadowMapBakerPass");
  success &= HasNoWarning(shadowsObserver, "vtkShadowMapPass");
  success &= HasNoWarning(bakerObserver, "vtkShadowMapBakerPass");
  success &= IsBackendImplementation(camera, "vtkCameraPass");
  success &= IsBackendImplementation(ssao, "vtkSSAOPass");
  success &= IsBackendImplementation(toneMapping, "vtkToneMappingPass");
  success &= HasNoWarning(clearObserver, "vtkClearRGBPass");
  success &= HasNoWarning(cameraObserver, "vtkCameraPass");
  success &= HasNoWarning(ssaoObserver, "vtkSSAOPass");
  success &= HasNoWarning(toneMappingObserver, "vtkToneMappingPass");

  // VTK_DEPRECATED_IN_9_8_0 Remove these checks with the warning.
  success &= WarnsOnce<DirectCameraPass>(renderer, "vtkCameraPass", "vtkOpenGLCameraPass");
  success &= WarnsOnce<DirectClearRGBPass>(renderer, "vtkClearRGBPass", "vtkOpenGLClearRGBPass");
  success &=
    WarnsOnce<DirectToneMappingPass>(renderer, "vtkToneMappingPass", "vtkOpenGLToneMappingPass");
  success &= WarnsOnce<DirectShadowMapBakerPass>(
    renderer, "vtkShadowMapBakerPass", "vtkOpenGLShadowMapBakerPass");
  success &= WarnsOnce<DirectShadowMapPass>(renderer, "vtkShadowMapPass", "vtkOpenGLShadowMapPass");
  success &= WarnsOnce<DirectSSAOPass>(renderer, "vtkSSAOPass", "vtkWebGPUSSAOPass");

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
