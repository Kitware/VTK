// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Verifies the annotation layer of vtkScivisView: text overlays and scalar bars
// are drawn by a non-interactive renderer above the scene, on top of geometry
// that covers them, while picking still reaches the scene; and the layer and
// the view's preparation on direct renders follow the view to a new window.

#include "ScivisTestUtilities.h"
#include "vtkCamera.h"
#include "vtkElevationFilter.h"
#include "vtkImageData.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPropCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkScalarBarActor.h"
#include "vtkScivisScalarBars.h"
#include "vtkScivisView.h"
#include "vtkSphereSource.h"
#include "vtkSurfaceRepresentation.h"
#include "vtkTextActor.h"
#include "vtkTextOverlayRepresentation.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

namespace
{
bool Holds(vtkRenderer* renderer, vtkProp* prop)
{
  vtkPropCollection* props = renderer->GetViewProps();
  props->InitTraversal();
  while (vtkProp* p = props->GetNextProp())
  {
    if (p == prop)
    {
      return true;
    }
  }
  return false;
}

// Pixels that are strongly red (the text color), anywhere in the window.
long RedPixels(vtkRenderWindow* window)
{
  vtkNew<vtkWindowToImageFilter> capture;
  capture->SetInput(window);
  capture->ShouldRerenderOff();
  capture->ReadFrontBufferOff();
  capture->Update();
  auto* pixels =
    vtkUnsignedCharArray::SafeDownCast(capture->GetOutput()->GetPointData()->GetScalars());
  const int comps = pixels->GetNumberOfComponents();
  long count = 0;
  for (vtkIdType i = 0; i < pixels->GetNumberOfTuples(); ++i)
  {
    const unsigned char* p = pixels->GetPointer(i * comps);
    if (p[0] > 200 && p[1] < 60 && p[2] < 60)
    {
      ++count;
    }
  }
  return count;
}
}

int TestScivisViewAnnotationLayer(int, char*[])
{
  vtkNew<vtkScivisView> view;
  view->GetRenderWindow()->SetOffScreenRendering(true);
  view->SetWindowSize(300, 300);
  view->SetGradientBackground(false);
  view->GetScalarBars()->SetAutoVisibility(true);

  vtkRenderer* annotations = view->GetAnnotationRenderer();
  CHECK(annotations && annotations != view->GetRenderer(), "no separate annotation renderer");
  CHECK(annotations->GetLayer() > view->GetRenderer()->GetLayer(),
    "annotations are not in a layer above the scene");
  CHECK(!annotations->GetInteractive(), "the annotation renderer takes interaction");

  // A sphere filling the window, and text right over it.
  vtkNew<vtkSphereSource> sphere;
  sphere->SetRadius(10);
  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkSurfaceRepresentation> rep;
  rep->SetInputConnection(elevation->GetOutputPort());
  rep->ColorByPointArray("Elevation");
  view->AddRepresentation(rep);
  vtkNew<vtkTextOverlayRepresentation> text;
  text->SetText("MMMM");
  text->SetFontSize(48);
  text->SetColor(1, 0, 0);
  text->SetPosition(60, 130);
  view->AddRepresentation(text);
  view->ResetCamera();
  view->GetRenderer()->GetActiveCamera()->Zoom(4); // the sphere covers everything
  view->Render();

  CHECK(Holds(annotations, text->GetTextActor()), "the text is not in the annotation layer");
  CHECK(!Holds(view->GetRenderer(), text->GetTextActor()), "the text is in the scene renderer");
  CHECK(view->GetScalarBars()->GetNumberOfBars() == 1, "no scalar bar");
  CHECK(Holds(annotations, view->GetScalarBars()->GetActor(0)),
    "the scalar bar is not in the annotation layer");
  CHECK(RedPixels(view->GetRenderWindow()) > 200, "the text is not drawn over the scene");

  // Under the text, the interactor finds the scene's renderer.
  CHECK(view->GetInteractor()->FindPokedRenderer(150, 150) == view->GetRenderer(),
    "picking under an annotation does not reach the scene");

  // A window given later gets the layer, and its direct renders prepare the
  // view (the scalar bar follows a change of coloring).
  vtkNew<vtkRenderWindow> window;
  window->SetOffScreenRendering(true);
  window->SetSize(300, 300);
  view->SetRenderWindow(window);
  CHECK(window->GetNumberOfLayers() >= 2, "the new window has no annotation layer");
  CHECK(annotations->GetRenderWindow() == window, "the annotation renderer did not move");
  rep->ColorBySolidColor();
  window->Render();
  CHECK(view->GetScalarBars()->GetNumberOfBars() == 0,
    "a direct render of the new window did not prepare the view");
  CHECK(RedPixels(window) > 200, "the text is not drawn in the new window");
  return EXIT_SUCCESS;
}
