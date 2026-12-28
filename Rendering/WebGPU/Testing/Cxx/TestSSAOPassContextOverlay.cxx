// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// A context actor drawn by a renderer with ambient occlusion keeps its color when the renderer
// switches between an explicit SSAO pass and UseSSAO, and when it is a layer over another one.

#include "vtkActor.h"
#include "vtkBrush.h"
#include "vtkContext2D.h"
#include "vtkContextActor.h"
#include "vtkContextItem.h"
#include "vtkContextScene.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPen.h"
#include "vtkPolyDataMapper.h"
#include "vtkRenderStepsPass.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAOPass.h"
#include "vtkSphereSource.h"
#include "vtkUnsignedCharArray.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
constexpr int WindowSize = 120;

// An opaque green square over the bottom left of the viewport.
class GreenSquare : public vtkContextItem
{
public:
  static GreenSquare* New();
  vtkTypeMacro(GreenSquare, vtkContextItem);

  bool Paint(vtkContext2D* painter) override
  {
    painter->GetBrush()->SetColor(0, 255, 0, 255);
    painter->GetPen()->SetColor(0, 255, 0, 255);
    painter->DrawQuad(10, 10, 50, 10, 50, 50, 10, 50);
    return true;
  }
};
vtkStandardNewMacro(GreenSquare);

void AddOverlayAndSphere(vtkRenderer* renderer)
{
  vtkNew<GreenSquare> square;
  vtkNew<vtkContextActor> overlay;
  overlay->GetScene()->AddItem(square);
  renderer->AddViewProp(overlay);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetCenter(0.6, 0.6, 0);
  sphere->SetRadius(0.3);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  renderer->AddActor(actor);
  renderer->ResetCamera();
}

bool CheckGreen(vtkRenderWindow* window, const std::string& label)
{
  vtkNew<vtkUnsignedCharArray> pixel;
  window->GetRGBACharPixelData(0, 0, WindowSize - 1, WindowSize - 1, 0, pixel);
  const unsigned char* p = pixel->GetPointer(4 * (30 * WindowSize + 30));
  const int r = p[0];
  const int g = p[1];
  const int b = p[2];
  if (r > 2 || g < 253 || b > 2)
  {
    std::cerr << label << " draws the context overlay as " << r << ", " << g << ", " << b
              << " rather than green\n";
    return false;
  }
  return true;
}
}

int TestSSAOPassContextOverlay(int, char*[])
{
  bool ok = true;

  // An explicit SSAO pass draws the overlay through its delegate into the stage texture, while the
  // renderer draws it into the render window after the stages with UseSSAO, so the context device
  // must rebuild its pipelines whenever the renderer switches between the two.
  {
    vtkNew<vtkRenderer> renderer;
    renderer->SetBackground(0.9, 0.3, 0.2);
    AddOverlayAndSphere(renderer);
    vtkNew<vtkRenderWindow> window;
    window->SetSize(WindowSize, WindowSize);
    window->AddRenderer(renderer);
    window->Render();
    ok &= CheckGreen(window, "The renderer without SSAO");
    vtkNew<vtkRenderStepsPass> steps;
    vtkNew<vtkSSAOPass> ssao;
    static_cast<vtkImageProcessingPass*>(ssao)->SetDelegatePass(steps);
    renderer->UseSSAOOn();
    for (const bool explicitPass : { true, false, true, false, true })
    {
      renderer->SetPass(explicitPass ? ssao.Get() : nullptr);
      window->Render();
      ok &= CheckGreen(window, explicitPass ? "vtkSSAOPass" : "UseSSAO");
    }
    renderer->SetPass(nullptr);
    renderer->UseFXAAOn();
    window->Render();
    ok &= CheckGreen(window, "UseSSAO with FXAA");
    ssao->ReleaseGraphicsResources(window);
  }

  // The stage composites a layer over the one below by its alpha, so the overlay must write its
  // coverage.
  for (const bool explicitPass : { false, true })
  {
    vtkNew<vtkRenderer> below;
    below->SetBackground(0.2, 0.3, 0.4);
    vtkNew<vtkRenderer> over;
    over->SetLayer(1);
    AddOverlayAndSphere(over);
    if (explicitPass)
    {
      vtkNew<vtkRenderStepsPass> steps;
      vtkNew<vtkSSAOPass> ssao;
      static_cast<vtkImageProcessingPass*>(ssao)->SetDelegatePass(steps);
      over->SetPass(ssao);
    }
    else
    {
      over->UseSSAOOn();
    }
    vtkNew<vtkRenderWindow> window;
    window->SetNumberOfLayers(2);
    window->SetSize(WindowSize, WindowSize);
    window->AddRenderer(below);
    window->AddRenderer(over);
    window->Render();
    ok &= CheckGreen(window, explicitPass ? "vtkSSAOPass in a layer" : "UseSSAO in a layer");
  }

  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
