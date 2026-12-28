// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// The WebGPU shadow map passes need a renderer of their backend. Checks that with another
// renderer, as when an application creates them by name, they warn once, draw no shadows and do
// not crash, and that the shadow map pass still renders its delegate.

#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkRenderPass.h"
#include "vtkRenderState.h"
#include "vtkRenderer.h"
#include "vtkTestErrorObserver.h"
#include "vtkWebGPUShadowMapBakerPass.h"
#include "vtkWebGPUShadowMapPass.h"

#include <cstdlib>
#include <iostream>

namespace
{
// A renderer of no rendering backend.
class OtherRenderer : public vtkRenderer
{
public:
  static OtherRenderer* New();
  vtkTypeMacro(OtherRenderer, vtkRenderer);
};
vtkStandardNewMacro(OtherRenderer);

class CountingPass : public vtkRenderPass
{
public:
  static CountingPass* New();
  vtkTypeMacro(CountingPass, vtkRenderPass);
  void Render(const vtkRenderState*) override { ++this->Calls; }
  int Calls = 0;
};
vtkStandardNewMacro(CountingPass);

bool WarnedOnce(vtkTest::ErrorObserver* observer, const char* name)
{
  if (observer->GetNumberOfWarnings() != 1)
  {
    std::cerr << name << " warned " << observer->GetNumberOfWarnings()
              << " times over two frames, expected once.\n";
    return false;
  }
  return true;
}
}

int TestWebGPUShadowMapPassOtherRenderer(int, char*[])
{
  vtkNew<OtherRenderer> renderer;
  vtkRenderState state(renderer);
  bool success = true;

  vtkNew<vtkWebGPUShadowMapBakerPass> baker;
  vtkNew<vtkTest::ErrorObserver> bakerObserver;
  baker->AddObserver(vtkCommand::WarningEvent, bakerObserver);
  baker->Render(&state);
  baker->Render(&state);
  success &= WarnedOnce(bakerObserver, "vtkWebGPUShadowMapBakerPass");
  if (baker->GetHasShadows())
  {
    std::cerr << "vtkWebGPUShadowMapBakerPass reports shadows without a renderer of its backend.\n";
    success = false;
  }

  vtkNew<vtkWebGPUShadowMapPass> shadows;
  vtkNew<CountingPass> delegate;
  shadows->SetDelegatePass(delegate);
  vtkNew<vtkTest::ErrorObserver> shadowsObserver;
  shadows->AddObserver(vtkCommand::WarningEvent, shadowsObserver);
  shadows->Render(&state);
  shadows->Render(&state);
  success &= WarnedOnce(shadowsObserver, "vtkWebGPUShadowMapPass");
  if (delegate->Calls != 2)
  {
    std::cerr << "vtkWebGPUShadowMapPass rendered its delegate " << delegate->Calls
              << " times over two frames, expected twice.\n";
    success = false;
  }
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
