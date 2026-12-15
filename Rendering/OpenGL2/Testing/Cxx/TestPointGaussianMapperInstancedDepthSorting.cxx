// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkOpenGLPointGaussianMapper.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWindowToImageFilter.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

#define CHECK(condition)                                                                           \
  do                                                                                               \
  {                                                                                                \
    if (!(condition))                                                                              \
    {                                                                                              \
      std::cerr << "Line " << __LINE__ << ": check failed: " #condition << std::endl;              \
      return EXIT_FAILURE;                                                                         \
    }                                                                                              \
  } while (false)

// Check CPU-sorted instancing through actual alpha-blended pixels, including on
// WebGL2 where geometry shaders and GPU buffer mapping are unavailable. Two
// overlapping Gaussians have different colors, opacities, scales, and SH values.
// Texture lookups must preserve attributes and original SH point IDs after sorting.
// Exercise camera reversals, repeated renders, actor rotation, input changes,
// vertex subsets, and graphics-resource recreation without an image baseline.
int TestPointGaussianMapperInstancedDepthSorting(int, char*[])
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(0, 0, -0.25);
  points->InsertNextPoint(0, 0, 0);
  points->InsertNextPoint(0, 0, 0.25);
  vtkNew<vtkPolyData> data;
  data->SetPoints(points);
  vtkNew<vtkCellArray> vertices;
  for (vtkIdType id : { 2, 0 })
  {
    vertices->InsertNextCell(1, &id);
  }
  data->SetVerts(vertices);
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetNumberOfComponents(3);
  colors->InsertNextTuple3(0, 0, 180);
  colors->InsertNextTuple3(0, 255, 0);
  colors->InsertNextTuple3(180, 0, 0);
  data->GetPointData()->SetScalars(colors);
  vtkNew<vtkFloatArray> opacity;
  opacity->SetName("opacity");
  opacity->InsertNextValue(0.25);
  opacity->InsertNextValue(1);
  opacity->InsertNextValue(0.5);
  data->GetPointData()->AddArray(opacity);
  vtkNew<vtkFloatArray> scales;
  scales->SetName("scale");
  scales->SetNumberOfComponents(3);
  scales->InsertNextTuple3(0.12, 0.18, 0.23);
  scales->InsertNextTuple3(0.2, 0.2, 0.2);
  scales->InsertNextTuple3(0.18, 0.12, 0.15);
  data->GetPointData()->AddArray(scales);
  vtkNew<vtkFloatArray> rotations;
  rotations->SetName("rot");
  rotations->SetNumberOfComponents(4);
  for (int i = 0; i < 3; ++i)
  {
    rotations->InsertNextTuple4(1, 0, 0, 0);
  }
  data->GetPointData()->AddArray(rotations);
  vtkNew<vtkUnsignedCharArray> sh;
  sh->SetName("customSH1");
  sh->SetNumberOfComponents(9);
  sh->SetNumberOfTuples(3);
  sh->FillValue(128);
  // The m=0 RGB coefficient begins at component 3 of the degree-one tuple.
  sh->SetComponent(0, 3, 153);
  sh->SetComponent(2, 4, 153);
  data->GetPointData()->AddArray(sh);
  vtkNew<vtkOpenGLPointGaussianMapper> mapper;
  mapper->SetInputData(data);
  mapper->SetSHDegree1Array("customSH1");
  mapper->SetColorModeToDirectScalars();
  mapper->SetOpacityArray("opacity");
  mapper->SetScaleArray("scale");
  mapper->SetRotationArray("rot");
  mapper->AnisotropicOn();
  mapper->EmissiveOff();
  mapper->UseInstancingOn();
  mapper->UseDepthSortingOn();
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->ForceTranslucentOn();
  actor->GetProperty()->LightingOff();
  vtkNew<vtkRenderer> renderer;
  renderer->UseOITOff();
  renderer->SetBackground(0, 0, 0);
  renderer->AddActor(actor);
  auto* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  camera->SetParallelScale(1);
  camera->SetFocalPoint(0, 0, 0);
  vtkNew<vtkRenderWindow> window;
  // Preserve the requested pixel dimensions despite native window size constraints.
  window->OffScreenRenderingOn();
  window->AddRenderer(renderer);
  // An odd size puts the center pixel exactly at the Gaussian centers.
  window->SetSize(65, 65);
  window->SetMultiSamples(0);
  for (int change = 0; change < 5; ++change)
  {
    if (change == 2)
    {
      // Reverse the depth order through the actor rather than the camera.
      actor->SetOrientation(0, 180, 0);
    }
    if (change == 3)
    {
      points->SetPoint(0, 0, 0, 0.5);
      points->Modified();
      opacity->SetValue(0, 0.75);
      opacity->Modified();
    }
    for (const int sign : { 1, -1, 1 })
    {
      camera->SetPosition(0, 0, 4 * sign);
      renderer->ResetCameraClippingRange();
      window->Render();
      // With identity or a 180-degree Y rotation, the model-space view has
      // only a Z component. Evaluate the degree-one SH and alpha blending
      // independently of the mapper to obtain the expected center pixel.
      const int viewZ = sign * (change >= 2 ? 1 : -1);
      double rgb[2][3];
      double alpha[2] = { (change >= 3 ? 191 : 63) / 255.0, change == 4 ? 0.0 : 127 / 255.0 };
      for (int i = 0; i < 2; ++i)
      {
        const int id = 2 * i;
        for (int c = 0; c < 3; ++c)
        {
          const double shCoefficient = ((i == 0 && c == 0) || (i == 1 && c == 1)) ? 0.2 : 1.0 / 255;
          rgb[i][c] = std::clamp(
            colors->GetComponent(id, c) / 255.0 + 0.48860251 * viewZ * shCoefficient, 0.0, 1.0);
        }
      }
      const bool firstIsNear = change >= 3 ? viewZ < 0 : viewZ > 0;
      const int near = firstIsNear ? 0 : 1;
      const int far = 1 - near;
      vtkNew<vtkWindowToImageFilter> capture;
      capture->SetInput(window);
      capture->ReadFrontBufferOff();
      capture->ShouldRerenderOff();
      capture->Update();
      for (int c = 0; c < 3; ++c)
      {
        const double expected =
          255 * (rgb[near][c] * alpha[near] + rgb[far][c] * alpha[far] * (1 - alpha[near]));
        const double actual = capture->GetOutput()->GetScalarComponentAsDouble(32, 32, 0, c);
        if (!(std::abs(actual - expected) <= 3))
        {
          const int* windowSize = window->GetSize();
          const int* dimensions = capture->GetOutput()->GetDimensions();
          std::cerr << "Instanced depth sorting pixel mismatch: change=" << change
                    << ", sign=" << sign << ", viewZ=" << viewZ << ", channel=" << c
                    << ", actual=" << actual << ", expected=" << expected
                    << ", near point ID=" << 2 * near << ", far point ID=" << 2 * far
                    << ", sample=(32, 32), window size=(" << windowSize[0] << ", " << windowSize[1]
                    << "), image dimensions=(" << dimensions[0] << ", " << dimensions[1] << ", "
                    << dimensions[2] << ")" << std::endl;
          for (const vtkIdType id : { 0, 2 })
          {
            double model[4] = { 0, 0, 0, 1 }, world[4];
            points->GetPoint(id, model);
            actor->GetMatrix()->MultiplyPoint(model, world);
            renderer->SetWorldPoint(world);
            renderer->WorldToDisplay();
            const double* display = renderer->GetDisplayPoint();
            std::cerr << "Point " << id << " projected center=(" << display[0] << ", " << display[1]
                      << ", " << display[2] << ")" << std::endl;
          }
        }
        CHECK(std::abs(actual - expected) <= 3);
      }
    }
    if (change == 1)
    {
      mapper->ReleaseGraphicsResources(window);
    }
    if (change == 3)
    {
      // Remove the red Gaussian. The remaining instance must still use point
      // zero's opacity and SH coefficients rather than its old instance slot.
      vertices->Reset();
      vtkIdType id = 0;
      vertices->InsertNextCell(1, &id);
      vertices->Modified();
    }
  }
  // IDs above 65535 exercise the third packed ID byte and multiple texture
  // rows. Unreferenced points must not be drawn; turning sorting off must use
  // the original Verts order rather than the last sorted order.
  vtkNew<vtkPoints> sparsePoints;
  vtkNew<vtkUnsignedCharArray> sparseColors;
  constexpr vtkIdType farId = 65536;
  constexpr vtkIdType nearId = 65538;
  sparseColors->SetNumberOfComponents(4);
  for (vtkIdType id = 0; id <= nearId; ++id)
  {
    sparsePoints->InsertNextPoint(0, 0, 0);
    sparseColors->InsertNextTuple4(0, 255, 0, 255);
  }
  sparsePoints->SetPoint(farId, 0, 0, -0.25);
  sparsePoints->SetPoint(nearId, 0, 0, 0.25);
  sparseColors->SetTuple4(farId, 0, 0, 255, 128);
  sparseColors->SetTuple4(nearId, 255, 0, 0, 128);
  vtkNew<vtkPolyData> sparseData;
  sparseData->SetPoints(sparsePoints);
  sparseData->GetPointData()->SetScalars(sparseColors);
  vtkNew<vtkCellArray> sparseVertices;
  for (vtkIdType id : { nearId, farId })
  {
    sparseVertices->InsertNextCell(1, &id);
  }
  sparseData->SetVerts(sparseVertices);
  mapper->SetInputData(sparseData);
  mapper->AnisotropicOff();
  mapper->SetOpacityArray(nullptr);
  mapper->SetScaleArray(nullptr);
  mapper->SetScaleFactor(0.15);
  actor->SetOrientation(0, 0, 0);
  camera->SetPosition(0, 0, 4);
  for (bool sorting : { true, false, true })
  {
    mapper->SetUseDepthSorting(sorting);
    renderer->ResetCameraClippingRange();
    window->Render();
    vtkNew<vtkWindowToImageFilter> capture;
    capture->SetInput(window);
    capture->ReadFrontBufferOff();
    capture->ShouldRerenderOff();
    capture->Update();
    // Red is the near splat and blue the far one. Sorting draws red over blue,
    // while the Verts order draws blue over red.
    const double over = 128.0;
    const double under = 128.0 * 127 / 255;
    const double expected[3] = { sorting ? over : under, 0.0, sorting ? under : over };
    for (int c = 0; c < 3; ++c)
    {
      const double actual = capture->GetOutput()->GetScalarComponentAsDouble(32, 32, 0, c);
      CHECK(std::abs(actual - expected[c]) <= 3);
    }
  }
  return EXIT_SUCCESS;
}
