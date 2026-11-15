// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkAnariTestUtilities.h"
#include "vtkCornerAnnotation.h"
#include "vtkLegendBoxActor.h"
#include "vtkLookupTable.h"
#include "vtkNew.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty2D.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkScalarBarActor.h"
#include "vtkSphereSource.h"
#include "vtkTesting.h"
#include "vtkTextActor.h"
#include "vtkTextProperty.h"

#include <cstdlib>
#include <cstring>

/**
 * 2D props draw themselves in the pure-ANARI render window, laid out by their
 * own code as under OpenGL: scalar bars in both orientations with a log-scale
 * and an indexed lookup table, range and NaN swatches, frame and background;
 * rotated text with a shadow; a corner annotation; a legend box; and text in
 * an additional renderer layer.
 */
int TestAnariActor2D(int argc, char* argv[])
{
  bool useDebugDevice = false;
  for (int i = 0; i < argc; i++)
  {
    if (!strcmp(argv[i], "--trace"))
    {
      useDebugDevice = true;
    }
  }

  vtkNew<vtkSphereSource> sphere;
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(32);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);

  vtkNew<vtkRenderer> renderer;
  renderer->AddActor(actor);
  renderer->SetBackground(0.1, 0.1, 0.2);

  // Vertical log-scale bar with every swatch, a frame and a background.
  vtkNew<vtkLookupTable> logTable;
  logTable->SetScaleToLog10();
  logTable->SetTableRange(1, 1000);
  logTable->SetNumberOfTableValues(12);
  logTable->SetNanColor(1, 0, 1, 1);
  logTable->SetBelowRangeColor(0.2, 0.2, 0.2, 1);
  logTable->SetAboveRangeColor(1, 1, 1, 1);
  logTable->UseBelowRangeColorOn();
  logTable->UseAboveRangeColorOn();
  logTable->Build();
  vtkNew<vtkScalarBarActor> logBar;
  logBar->SetLookupTable(logTable);
  logBar->SetTitle("Log");
  logBar->SetNumberOfLabels(4);
  logBar->DrawNanAnnotationOn();
  logBar->DrawBelowRangeSwatchOn();
  logBar->DrawAboveRangeSwatchOn();
  logBar->DrawFrameOn();
  logBar->GetFrameProperty()->SetColor(1, 1, 0);
  logBar->DrawBackgroundOn();
  logBar->GetBackgroundProperty()->SetColor(0.3, 0.3, 0.3);
  logBar->GetBackgroundProperty()->SetOpacity(0.5);
  logBar->SetPosition(0.82, 0.15);
  logBar->SetPosition2(0.16, 0.8);
  renderer->AddViewProp(logBar);

  // Horizontal bar of an indexed (categorical) table with annotations.
  vtkNew<vtkLookupTable> categories;
  categories->IndexedLookupOn();
  categories->SetNumberOfTableValues(3);
  categories->SetTableValue(0, 0.9, 0.3, 0.3);
  categories->SetTableValue(1, 0.3, 0.9, 0.3);
  categories->SetTableValue(2, 0.3, 0.3, 0.9);
  categories->SetAnnotation(vtkVariant(0), "low");
  categories->SetAnnotation(vtkVariant(1), "mid");
  categories->SetAnnotation(vtkVariant(2), "high");
  vtkNew<vtkScalarBarActor> categoryBar;
  categoryBar->SetLookupTable(categories);
  categoryBar->SetOrientationToHorizontal();
  categoryBar->SetTitle("Category");
  categoryBar->SetPosition(0.1, 0.1);
  categoryBar->SetPosition2(0.6, 0.16);
  renderer->AddViewProp(categoryBar);

  // Rotated, shadowed text.
  vtkNew<vtkTextActor> text;
  text->SetInput("Rotated ANARI");
  text->SetPosition(40, 90);
  text->GetTextProperty()->SetFontSize(20);
  text->GetTextProperty()->SetColor(1, 0.8, 0.2);
  text->GetTextProperty()->ShadowOn();
  text->GetTextProperty()->SetOrientation(30);
  renderer->AddViewProp(text);

  vtkNew<vtkCornerAnnotation> corner;
  corner->SetText(vtkCornerAnnotation::UpperLeft, "Corner\nannotation");
  corner->SetMaximumFontSize(14);
  renderer->AddViewProp(corner);

  vtkNew<vtkLegendBoxActor> legend;
  legend->SetNumberOfEntries(2);
  legend->SetEntryString(0, "first");
  legend->SetEntryColor(0, 1, 0.5, 0);
  legend->SetEntryString(1, "second");
  legend->SetEntryColor(1, 0, 0.7, 1);
  legend->BorderOn();
  legend->SetPosition(0.55, 0.7);
  legend->SetPosition2(0.25, 0.15);
  renderer->AddViewProp(legend);

  // Text in a layer above the main renderer.
  vtkNew<vtkRenderer> layer;
  layer->SetLayer(1);
  vtkNew<vtkTextActor> layerText;
  layerText->SetInput("Layer text");
  layerText->SetPosition(150, 260);
  layerText->GetTextProperty()->SetFontSize(16);
  layerText->GetTextProperty()->BoldOn();
  layer->AddViewProp(layerText);

  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(400, 300);
  renderWindow->SetNumberOfLayers(2);
  renderWindow->AddRenderer(renderer);
  renderWindow->AddRenderer(layer);
  vtkAnariTestUtilities::SetParameterDefaults(renderWindow, useDebugDevice, "TestAnariActor2D");
  renderWindow->Render();

  const int result = vtkRegressionTestImage(renderWindow);
  return result == vtkTesting::PASSED ? EXIT_SUCCESS : EXIT_FAILURE;
}
