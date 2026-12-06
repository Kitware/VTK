// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Changes one vtkWebGPUImageResliceMapper while it is on the screen, and checks every frame
// against the CPU. See vtkWebGPUImageResliceTestHelpers.h.
//
// The mapper uploads the image once and then only rewrites a uniform buffer, and its draw call
// sits in the render bundle of the renderer, which is replayed until something invalidates it.
// A change that is not followed all the way to the device leaves the previous frame on the
// screen, or a bundle that still draws with a texture the mapper has replaced.

#include "vtkWebGPUImageResliceTestHelpers.h"

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkImageShiftScale.h"
#include "vtkLogger.h"
#include "vtkLookupTable.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPUImageResliceMapper.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <string>

namespace
{
using namespace vtkWebGPUImageResliceTest;

void SetWindowLevel(vtkImageProperty* property, int scalarType, double offset)
{
  property->SetColorWindow(2.0 * Amplitude(scalarType));
  property->SetColorLevel(Middle(scalarType, offset));
}
}

int TestWebGPUImageResliceMapperUpdates(int, char*[])
{
  auto image = MakeImage(VTK_SHORT, 1, 1000.0);

  vtkNew<vtkImageResliceMapper> created;
  auto* mapper = vtkWebGPUImageResliceMapper::SafeDownCast(created);
  if (mapper == nullptr)
  {
    std::cout << "FAILED: the factory did not return the WebGPU mapper\n";
    return EXIT_FAILURE;
  }
  mapper->SetInputData(image);
  ConfigureForComparison(mapper);

  vtkNew<vtkImageSlice> slice;
  slice->SetMapper(mapper);
  vtkImageProperty* property = slice->GetProperty();
  property->SetInterpolationTypeToLinear();
  SetWindowLevel(property, VTK_SHORT, 1000.0);

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(Background[0], Background[1], Background[2]);
  renderer->AddViewProp(slice);
  vtkNew<vtkRenderWindow> window;
  window->SetMultiSamples(0);
  window->SetSize(220, 190);
  window->AddRenderer(renderer);

  vtkCamera* camera = renderer->GetActiveCamera();
  camera->ParallelProjectionOn();
  renderer->ResetCamera();
  camera->Azimuth(25.0);
  camera->Elevation(15.0);
  camera->OrthogonalizeViewUp();

  bool passed = true;
  const auto frame = [&](const std::string& name, double allowedOutliers = 0.0)
  {
    renderer->ResetCameraClippingRange();
    window->Render();
    if (!mapper->GetGPUResliceActive())
    {
      std::cout << "FAILED " << name << ": the image was not sliced on the GPU\n";
      passed = false;
      return;
    }
    Comparison comparison;
    comparison.AllowedOutliers = allowedOutliers;
    passed &= CompareWithCPU(name, window, slice, comparison);
  };

  frame("first frame");

  // The slice follows the focal point.
  double direction[3];
  camera->GetDirectionOfProjection(direction);
  double focalPoint[3];
  double position[3];
  camera->GetFocalPoint(focalPoint);
  camera->GetPosition(position);
  for (int i = 0; i < 3; ++i)
  {
    focalPoint[i] += 4.3 * direction[i];
    position[i] += 4.3 * direction[i];
  }
  camera->SetFocalPoint(focalPoint);
  camera->SetPosition(position);
  frame("slice moved");

  camera->Azimuth(-40.0);
  camera->Roll(20.0);
  frame("camera turned");

  property->SetColorWindow(300.0);
  property->SetColorLevel(1100.0);
  frame("window and level");
  SetWindowLevel(property, VTK_SHORT, 1000.0);

  property->SetInterpolationTypeToCubic();
  frame("cubic interpolation");
  property->SetInterpolationTypeToLinear();

  mapper->SetSlabThickness(6.0);
  mapper->SetSlabTypeToMax();
  frame("slab", 0.001);
  mapper->SetSlabThickness(0.0);
  frame("slab removed");

  // The voxels change in place, so the texture is the same one with new contents.
  vtkDataArray* scalars = image->GetPointData()->GetScalars();
  for (vtkIdType i = 0; i < scalars->GetNumberOfTuples(); ++i)
  {
    scalars->SetComponent(i, 0, 2000.0 - scalars->GetComponent(i, 0));
  }
  scalars->Modified();
  frame("voxels changed");

  vtkNew<vtkLookupTable> table;
  table->SetNumberOfTableValues(64);
  table->SetHueRange(0.0, 0.66);
  table->Build();
  property->SetLookupTable(table);
  frame("lookup table", 0.001);
  table->SetHueRange(0.5, 1.0);
  table->SetNumberOfTableValues(32);
  table->Build();
  frame("lookup table changed", 0.001);
  // vtkScalarsToColors::SetAlpha() changes the colors without modifying the table.
  table->SetAlpha(0.4);
  frame("lookup table with another alpha", 0.001);
  table->SetAlpha(1.0);
  property->SetLookupTable(nullptr);
  frame("lookup table removed");

  // Other dimensions need another texture, and with it another bind group.
  const int otherDimensions[3] = { 30, 44, 21 };
  auto larger = MakeImage(VTK_SHORT, 1, 1000.0, otherDimensions);
  mapper->SetInputData(larger);
  frame("image of another size");

  // Another scalar type needs another kind of texture, and with it another pipeline.
  auto floats = MakeImage(VTK_FLOAT, 1, 1000.0);
  mapper->SetInputData(floats);
  frame("float image");
  auto bytes = MakeImage(VTK_UNSIGNED_CHAR, 3, 0.0);
  mapper->SetInputData(bytes);
  SetWindowLevel(property, VTK_UNSIGNED_CHAR, 0.0);
  frame("RGB unsigned char image");
  mapper->SetInputData(image);
  SetWindowLevel(property, VTK_SHORT, 1000.0);
  frame("first image again");

  // With streaming the pipeline only delivers the part of the image the slice needs, and that
  // part is what the texture holds. It takes a filter to deliver a part: an image handed over
  // with SetInputData() always arrives whole.
  vtkNew<vtkImageShiftScale> passThrough;
  passThrough->SetInputData(image);
  passThrough->SetOutputScalarTypeToShort();
  mapper->SetInputConnection(passThrough->GetOutputPort());
  mapper->StreamingOn();
  frame("streaming");
  if (mapper->GetInput()->GetNumberOfPoints() >= image->GetNumberOfPoints())
  {
    std::cout << "FAILED streaming: the pipeline delivered the whole image\n";
    passed = false;
  }
  camera->GetDirectionOfProjection(direction);
  camera->GetFocalPoint(focalPoint);
  camera->GetPosition(position);
  for (int i = 0; i < 3; ++i)
  {
    focalPoint[i] -= 5.1 * direction[i];
    position[i] -= 5.1 * direction[i];
  }
  camera->SetFocalPoint(focalPoint);
  camera->SetPosition(position);
  frame("streaming, slice moved");

  // A slice that moves a little at a time near the end of a long image asks for parts of it of
  // slightly different sizes. The texture has room for them, so it is not made again for each.
  {
    double savedFocalPoint[3];
    double savedPosition[3];
    double savedViewUp[3];
    camera->GetFocalPoint(savedFocalPoint);
    camera->GetPosition(savedPosition);
    camera->GetViewUp(savedViewUp);
    const double savedScale = camera->GetParallelScale();
    const int tallDimensions[3] = { 40, 36, 90 };
    auto tall = MakeImage(VTK_SHORT, 1, 1000.0, tallDimensions);
    passThrough->SetInputData(tall);
    renderer->ResetCamera();
    camera->Elevation(20.0);
    camera->OrthogonalizeViewUp();
    camera->Zoom(2.5);
    camera->GetDirectionOfProjection(direction);
    camera->GetFocalPoint(focalPoint);
    camera->GetPosition(position);
    for (int i = 0; i < 3; ++i)
    {
      focalPoint[i] += 72.0 * direction[i];
      position[i] += 72.0 * direction[i];
    }
    camera->SetFocalPoint(focalPoint);
    camera->SetPosition(position);

    int texturesMade = 0;
    auto* wgpuWindow = vtkWebGPURenderWindow::SafeDownCast(window);
    const bool countTextures = vtkLogger::IsEnabled() && wgpuWindow != nullptr;
    if (countTextures)
    {
      wgpuWindow->GetWGPUConfiguration()->SetGPUMemoryLogVerbosity(vtkLogger::VERBOSITY_INFO);
      vtkLogger::AddCallback(
        "TestWebGPUImageResliceMapperUpdates",
        [](void* count, const vtkLogger::Message& message)
        {
          if (std::string(message.message).find("Create texture {label: \"ImageResliceVolume\"") !=
            std::string::npos)
          {
            ++*static_cast<int*>(count);
          }
        },
        &texturesMade, vtkLogger::VERBOSITY_INFO);
    }
    int sizes = 0;
    int lastSize[3] = { 0, 0, 0 };
    for (int step = 0; step < 12; ++step)
    {
      for (int i = 0; i < 3; ++i)
      {
        focalPoint[i] -= 3.0 * direction[i];
        position[i] -= 3.0 * direction[i];
      }
      camera->SetFocalPoint(focalPoint);
      camera->SetPosition(position);
      renderer->ResetCameraClippingRange();
      window->Render();
      // The slice starts as a sliver at the end of the image.
      Comparison sliver;
      sliver.MinimumInside = 300;
      const std::string name = "streaming, slice swept, step " + std::to_string(step);
      passed &= mapper->GetGPUResliceActive() && CompareWithCPU(name, window, slice, sliver);
      int size[3];
      mapper->GetInput()->GetDimensions(size);
      sizes += std::equal(size, size + 3, lastSize) ? 0 : 1;
      std::copy_n(size, 3, lastSize);
    }
    if (countTextures)
    {
      vtkLogger::RemoveCallback("TestWebGPUImageResliceMapperUpdates");
      wgpuWindow->GetWGPUConfiguration()->SetGPUMemoryLogVerbosity(vtkLogger::VERBOSITY_TRACE);
      const bool reused = sizes > 3 && texturesMade <= 3;
      std::cout << (reused ? "passed " : "FAILED ") << "streaming, slice swept: " << sizes
                << " sizes of the part of the image took " << texturesMade << " textures\n";
      passed &= reused;
    }
    passThrough->SetInputData(image);
    camera->SetFocalPoint(savedFocalPoint);
    camera->SetPosition(savedPosition);
    camera->SetViewUp(savedViewUp);
    camera->SetParallelScale(savedScale);
  }
  frame("streaming, slice back");

  // A prop that shares the mapper takes the GPU path only while no other prop draws it, but a
  // hidden prop draws nothing.
  {
    vtkNew<vtkImageSlice> partner;
    partner->SetMapper(mapper);
    partner->SetProperty(property);
    renderer->AddViewProp(partner);
    window->Render();
    slice->VisibilityOff();
    window->Render();
    const bool partnerOnGPU = mapper->GetGPUResliceActive();
    std::cout << (partnerOnGPU ? "passed " : "FAILED ")
              << "streaming: a prop takes the GPU path once the other one is hidden\n";
    passed &= partnerOnGPU && CompareWithCPU("streaming, other prop hidden", window, partner);
    partner->VisibilityOff();
    slice->VisibilityOn();
    window->Render();
    renderer->RemoveViewProp(partner);
  }
  frame("streaming, back to one prop");

  property->SetInterpolationTypeToCubic();
  mapper->SetSlabThickness(5.0);
  mapper->SetSlabTypeToMean();
  frame("streaming, cubic slab", 0.001);
  property->SetInterpolationTypeToLinear();
  mapper->SetSlabThickness(0.0);
  mapper->StreamingOff();
  frame("streaming turned off");
  mapper->SetInputData(image);

  // To the CPU and back.
  mapper->UseGPUResliceOff();
  window->Render();
  if (mapper->GetGPUResliceActive())
  {
    std::cout << "FAILED: UseGPUResliceOff() still sliced on the GPU\n";
    passed = false;
  }
  mapper->UseGPUResliceOn();
  frame("back from the CPU");

  window->SetSize(260, 170);
  frame("window resized");

  // A prop drawn after the image has to find the bind group of the scene in place again. The
  // sphere sits in front of the slice, in the middle of the window.
  vtkNew<vtkSphereSource> sphereSource;
  sphereSource->SetRadius(4.0);
  sphereSource->SetThetaResolution(24);
  sphereSource->SetPhiResolution(24);
  camera->GetFocalPoint(focalPoint);
  camera->GetDirectionOfProjection(direction);
  sphereSource->SetCenter(focalPoint[0] - 10.0 * direction[0], focalPoint[1] - 10.0 * direction[1],
    focalPoint[2] - 10.0 * direction[2]);
  vtkNew<vtkPolyDataMapper> sphereMapper;
  sphereMapper->SetInputConnection(sphereSource->GetOutputPort());
  vtkNew<vtkActor> sphere;
  sphere->SetMapper(sphereMapper);
  sphere->GetProperty()->SetColor(1.0, 0.0, 0.0);
  sphere->GetProperty()->SetAmbient(1.0);
  sphere->GetProperty()->SetDiffuse(0.0);
  renderer->AddViewProp(sphere);
  renderer->ResetCameraClippingRange();
  window->Render();
  {
    const int* size = window->GetSize();
    vtkNew<vtkUnsignedCharArray> pixels;
    window->GetPixelData(0, 0, size[0] - 1, size[1] - 1, /*front=*/1, pixels);
    const vtkIdType middle = static_cast<vtkIdType>(size[1] / 2) * size[0] + size[0] / 2;
    const vtkIdType corner = static_cast<vtkIdType>(size[1] / 2) * size[0] + size[0] / 2 + 40;
    const bool sphereDrawn = pixels->GetTypedComponent(middle, 0) > 250 &&
      pixels->GetTypedComponent(middle, 1) < 5 && pixels->GetTypedComponent(middle, 2) < 5;
    const bool imageDrawn =
      pixels->GetTypedComponent(corner, 0) == pixels->GetTypedComponent(corner, 1) &&
      pixels->GetTypedComponent(corner, 1) == pixels->GetTypedComponent(corner, 2);
    std::cout << ((sphereDrawn && imageDrawn) ? "passed " : "FAILED ")
              << "a sphere in front of the image\n";
    passed &= sphereDrawn && imageDrawn;
  }
  renderer->RemoveViewProp(sphere);
  frame("sphere removed");

  // A second window has a device of its own, and so textures of its own. Going back and forth
  // between the two must not disturb either.
  {
    vtkNew<vtkImageSlice> otherSlice;
    otherSlice->SetMapper(mapper);
    otherSlice->SetProperty(property);
    vtkNew<vtkRenderer> otherRenderer;
    otherRenderer->SetBackground(Background[0], Background[1], Background[2]);
    otherRenderer->AddViewProp(otherSlice);
    otherRenderer->SetActiveCamera(camera);
    vtkNew<vtkRenderWindow> otherWindow;
    otherWindow->SetMultiSamples(0);
    otherWindow->SetSize(window->GetSize());
    otherWindow->AddRenderer(otherRenderer);
    for (int i = 0; i < 2; ++i)
    {
      otherRenderer->ResetCameraClippingRange();
      otherWindow->Render();
      passed &= mapper->GetGPUResliceActive() &&
        CompareWithCPU("second window, round " + std::to_string(i), otherWindow, otherSlice);
      frame("first window after the second, round " + std::to_string(i));
      camera->Azimuth(7.0);
    }
  }
  frame("second window gone");

  // Without render bundles the draw call is recorded into the render pass of every frame.
  if (auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer))
  {
    wgpuRenderer->UseRenderBundlesOff();
    frame("without render bundles");
    camera->Azimuth(10.0);
    frame("without render bundles, camera turned");
  }

  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
