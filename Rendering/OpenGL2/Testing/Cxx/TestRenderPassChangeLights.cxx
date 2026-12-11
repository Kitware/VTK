// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkNew.h"
#include "vtkOpenGLRenderPass.h"
#include "vtkOpenGLRenderer.h"
#include "vtkPolyDataMapper.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"

namespace
{
class vtkNoOpRenderPass : public vtkOpenGLRenderPass
{
public:
  static vtkNoOpRenderPass* New();
  vtkTypeMacro(vtkNoOpRenderPass, vtkOpenGLRenderPass);

  void Render(const vtkRenderState* s) override
  {
    this->PreRender(s);
    this->Delegate->Render(s);
    this->PostRender(s);
    this->NumberOfRenderedProps = this->Delegate->GetNumberOfRenderedProps();
  }

private:
  vtkNew<vtkRenderStepsPass> Delegate;
};
vtkStandardNewMacro(vtkNoOpRenderPass);
}

//------------------------------------------------------------------------------
int TestRenderPassChangeLights(int argc, char* argv[])
{
  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(400, 400);
  renderWindow->SetMultiSamples(0);

  vtkNew<vtkRenderWindowInteractor> iren;
  iren->SetRenderWindow(renderWindow);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(32);

  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());

  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkOpenGLRenderer> renderer;
  renderWindow->AddRenderer(renderer);
  renderer->AddActor(actor);
  renderer->ResetCamera();

  // The mapper keeps the shaders of both render passes, pass B is the active one
  vtkNew<::vtkNoOpRenderPass> passA;
  vtkNew<::vtkNoOpRenderPass> passB;
  renderer->SetPass(passA);
  renderWindow->Render();
  renderer->SetPass(passB);
  renderWindow->Render();

  // While pass A is inactive, set the first light's intensity to zero and add a new one
  vtkLight* firstLight = vtkLight::SafeDownCast(renderer->GetLights()->GetItemAsObject(0));
  if (firstLight)
  {
    firstLight->SetIntensity(0.0);
  }

  vtkNew<vtkLight> light;
  light->SetColor(1.0, 0.0, 0.0);
  light->SetPosition(1.0, 1.0, 1.0);
  light->SetFocalPoint(0.0, 0.0, 0.0);
  renderer->AddLight(light);

  // Pass B is rebuilt with the new light
  renderWindow->Render();

  // Pass A should be rebuilt with the new light too
  renderer->SetPass(passA);

  int retVal = vtkRegressionTestImage(renderWindow);
  if (retVal == vtkRegressionTester::DO_INTERACTOR)
  {
    iren->Start();
  }

  return !retVal;
}
