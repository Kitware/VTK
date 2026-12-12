// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellData.h"
#include "vtkCompositeDataDisplayAttributes.h"
#include "vtkCompositePolyDataMapper.h"
#include "vtkImageData.h"
#include "vtkLookupTable.h"
#include "vtkMultiBlockDataSet.h"
#include "vtkNew.h"
#include "vtkPlaneSource.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRegressionTestImage.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"

#include <array>

int TestCompositePolyDataMapperOpacityInheritance(int argc, char* argv[])
{
  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(1, 1, 1);
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(400, 800);
  window->AddRenderer(renderer);
  vtkNew<vtkRenderWindowInteractor> interactor;
  interactor->SetRenderWindow(window);

  // Rows: material, point/cell RGBA, LUT alpha, texture alpha, zero opacity, backface,
  // shared mapper. Columns: actor, parent, opaque leaf, transparent leaf.
  std::array<vtkSmartPointer<vtkCompositePolyDataMapper>, 7> mappers;
  std::array<vtkSmartPointer<vtkActor>, 7> actors;
  for (int row = 0; row < 7; ++row)
  {
    vtkNew<vtkMultiBlockDataSet> data;
    vtkNew<vtkMultiBlockDataSet> children;
    data->SetBlock(1, children);
    for (int column = 0; column < 4; ++column)
    {
      vtkNew<vtkPlaneSource> plane;
      const double x = 1.2 * column;
      const double y = 1.2 * (6 - row);
      plane->SetOrigin(x, y, 0);
      plane->SetPoint1(x + (row == 6 ? 0 : 1), y + (row == 6 ? 1 : 0), 0);
      plane->SetPoint2(x + (row == 6 ? 1 : 0), y + (row == 6 ? 0 : 1), 0);
      plane->Update();
      vtkPolyData* mesh = plane->GetOutput();
      if (row >= 1 && row <= 3)
      {
        vtkNew<vtkUnsignedCharArray> colors;
        colors->SetNumberOfComponents(4);
        colors->SetNumberOfTuples(row == 2 ? mesh->GetNumberOfCells() : mesh->GetNumberOfPoints());
        const unsigned char rgba[4] = { 255, 0, 0, 128 };
        for (vtkIdType i = 0; i < colors->GetNumberOfTuples(); ++i)
        {
          colors->SetTypedTuple(i, rgba);
        }
        if (row == 2)
        {
          mesh->GetCellData()->SetScalars(colors);
        }
        else
        {
          mesh->GetPointData()->SetScalars(colors);
        }
      }
      if (column == 0)
      {
        data->SetBlock(0, mesh);
      }
      else
      {
        children->SetBlock(column - 1, mesh);
      }
    }

    auto& mapper = mappers[row];
    mapper = vtkSmartPointer<vtkCompositePolyDataMapper>::New();
    vtkNew<vtkCompositeDataDisplayAttributes> attributes;
    mapper->SetCompositeDataDisplayAttributes(attributes);
    mapper->SetInputDataObject(data);
    mapper->SetScalarVisibility(row >= 1 && row <= 3);
    mapper->SetColorModeToDirectScalars();
    if (row == 2)
    {
      mapper->SetScalarModeToUseCellData();
    }
    if (row == 3)
    {
      vtkNew<vtkLookupTable> lut;
      lut->SetNumberOfTableValues(2);
      lut->SetTableValue(0, 1, 0, 0, 0.5);
      lut->SetTableValue(1, 1, 0, 0, 0.5);
      mapper->SetLookupTable(lut);
      mapper->SetColorModeToMapScalars();
      mapper->InterpolateScalarsBeforeMappingOn();
    }
    if (row >= 1 && row <= 3)
    {
      const double red[3] = { 1, 0, 0 };
      attributes->SetBlockColor(children, red);
    }

    auto& actor = actors[row];
    actor = vtkSmartPointer<vtkActor>::New();
    actor->SetMapper(mapper);
    actor->GetProperty()->SetColor(1, 0, 0);
    actor->GetProperty()->LightingOff();
    actor->GetProperty()->SetOpacity(row == 0 ? 0.5 : 0.25);
    if (row == 4)
    {
      vtkNew<vtkImageData> image;
      image->SetDimensions(2, 2, 1);
      image->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
      auto* pixels = static_cast<unsigned char*>(image->GetScalarPointer());
      for (int i = 0; i < 4; ++i)
      {
        pixels[4 * i] = pixels[4 * i + 1] = pixels[4 * i + 2] = 255;
        pixels[4 * i + 3] = 128;
      }
      vtkNew<vtkTexture> texture;
      texture->SetInputData(image);
      actor->SetTexture(texture);
    }
    if (row == 6)
    {
      vtkNew<vtkProperty> backface;
      backface->SetColor(1, 0, 0);
      backface->SetOpacity(0.75);
      actor->SetBackfaceProperty(backface);
      // The backface stays translucent even with an opaque block override.
      actor->ForceTranslucentOn();
    }
    renderer->AddActor(actor);
    mapper->SetBlockOpacity(2, 0.1);
    mapper->SetBlockOpacity(4, 0.2);
    mapper->SetBlockOpacity(5, 0.3);
  }
  vtkNew<vtkActor> sharedActor;
  sharedActor->SetMapper(mappers[1]);
  sharedActor->SetPosition(0, -7.2, 0);
  sharedActor->GetProperty()->LightingOff();
  sharedActor->GetProperty()->SetOpacity(0.75);
  renderer->AddActor(sharedActor);
  renderer->ResetCamera();
  renderer->GetActiveCamera()->ParallelProjectionOn();
  renderer->GetActiveCamera()->SetParallelScale(5.2);
  window->Render();

  actors[5]->GetProperty()->SetOpacity(0.0);
  for (const auto& mapper : mappers)
  {
    mapper->SetBlockOpacity(2, 0.5);
    mapper->SetBlockOpacity(4, 1.0);
    mapper->SetBlockOpacity(5, 0.0);
  }
  window->Render();
  // Equal actor and block opacities must remain independent.
  actors[0]->GetProperty()->SetOpacity(0.75);
  window->Render();
  const int result = vtkRegressionTestImageThreshold(window, 0.01);
  if (result == vtkRegressionTester::DO_INTERACTOR)
  {
    interactor->Start();
  }
  return !result;
}
