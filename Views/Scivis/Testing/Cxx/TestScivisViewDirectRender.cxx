// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Verifies that rendering a view's window directly -- as an interactor or an
// application streaming frames does, without going through
// vtkScivisView::Render() -- still brings the view up to date: pipelines
// execute and the scalar bars follow what is colored.

#include "ScivisTestUtilities.h"
#include "vtkElevationFilter.h"
#include "vtkNew.h"
#include "vtkRenderWindow.h"
#include "vtkScivisScalarBars.h"
#include "vtkScivisView.h"
#include "vtkSphereSource.h"
#include "vtkSurfaceRepresentation.h"

int TestScivisViewDirectRender(int, char*[])
{
  vtkNew<vtkScivisView> view;
  view->GetRenderWindow()->SetOffScreenRendering(true);
  view->GetRenderWindow()->SetSize(200, 150);
  view->GetScalarBars()->SetAutoVisibility(true);

  vtkNew<vtkSphereSource> sphere;
  vtkNew<vtkElevationFilter> elevation;
  elevation->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkSurfaceRepresentation> rep;
  rep->SetInputConnection(elevation->GetOutputPort());
  rep->ColorByPointArray("Elevation");
  view->AddRepresentation(rep);

  view->GetRenderWindow()->Render();
  CHECK(view->GetScalarBars()->GetNumberOfBars() == 1,
    "a direct render left " << view->GetScalarBars()->GetNumberOfBars() << " bars");

  // A change upstream shows up on the next direct render too.
  double before[6];
  CHECK(view->GetSceneBounds(before), "no bounds after the first render");
  sphere->SetRadius(2.0);
  view->GetRenderWindow()->Render();
  double after[6];
  CHECK(view->GetSceneBounds(after) && after[1] > before[1] * 3.5,
    "the direct render did not update the pipeline");

  // Coloring changes are followed as well.
  rep->ColorBySolidColor();
  view->GetRenderWindow()->Render();
  CHECK(view->GetScalarBars()->GetNumberOfBars() == 0, "the bar outlived its coloring");

  // Rendering through the view still works and prepares once.
  rep->ColorByPointArray("Elevation");
  view->Render();
  CHECK(view->GetScalarBars()->GetNumberOfBars() == 1, "Render() lost the bar");
  return EXIT_SUCCESS;
}
