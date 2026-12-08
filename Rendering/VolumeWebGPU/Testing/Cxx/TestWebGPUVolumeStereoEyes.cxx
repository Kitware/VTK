// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRTAnalyticSource.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"
#include "vtkVolume.h"

int TestWebGPUVolumeStereoEyes(int, char*[])
{
  using namespace vtkWebGPUVolumeTest;
  vtkNew<vtkRTAnalyticSource> source;
  source->SetWholeExtent(-15, 15, -15, 15, -15, 15);
  source->Update();
  double range[2];
  source->GetOutput()->GetScalarRange(range);

  vtkNew<vtkGPUVolumeRayCastMapper> mapper;
  if (!CheckClass(mapper, "vtkWebGPUVolumeRayCastMapper"))
  {
    return EXIT_FAILURE;
  }
  mapper->SetInputConnection(source->GetOutputPort());
  mapper->UseJitteringOff();
  mapper->AutoAdjustSampleDistancesOff();
  mapper->SetSampleDistance(0.5);
  vtkNew<vtkVolume> volume;
  volume->SetMapper(mapper);
  volume->SetProperty(MakeProperty(range));

  vtkNew<vtkSphereSource> sphere;
  sphere->SetCenter(6.0, -4.0, 22.0);
  sphere->SetRadius(5.0);
  sphere->SetThetaResolution(32);
  sphere->SetPhiResolution(32);
  vtkNew<vtkPolyDataMapper> sphereMapper;
  sphereMapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(sphereMapper);
  actor->GetProperty()->SetColor(0.9, 0.1, 0.2);

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.1, 0.2, 0.4);
  renderer->AddVolume(volume);
  renderer->AddActor(actor);
  renderer->GetActiveCamera()->SetPosition(0.0, 0.0, 110.0);
  renderer->GetActiveCamera()->SetFocalPoint(0.0, 0.0, 0.0);
  renderer->ResetCameraClippingRange();
  vtkNew<vtkRenderWindow> window;
  if (!CheckClass(window, "vtkWebGPURenderWindow"))
  {
    return EXIT_FAILURE;
  }
  window->SetSize(300, 300);
  window->AddRenderer(renderer);
  window->Render();
  window->StereoRenderOn();
  auto capture = [&](int mode)
  {
    window->SetStereoType(mode);
    window->Render();
    return Capture(window);
  };
  const auto left = capture(VTK_STEREO_LEFT);
  const auto right = capture(VTK_STEREO_RIGHT);
  bool passed = !left.Pixels.empty() && left.Pixels.size() == right.Pixels.size();
  if (LargestDifference(left, right) == 0)
  {
    std::cerr << "The volume scene must have different left and right images.\n";
    passed = false;
  }
  const auto repeatedRight = capture(VTK_STEREO_RIGHT);
  const auto emulate = capture(VTK_STEREO_EMULATE);
  const auto fake = capture(VTK_STEREO_FAKE);
  const int repeatDifference = LargestDifference(right, repeatedRight);
  const int emulateDifference = LargestDifference(right, emulate);
  const int fakeDifference = LargestDifference(left, fake);
  if (repeatDifference || emulateDifference || fakeDifference)
  {
    std::cerr << "Maximum volume image differences: repeated RIGHT = " << repeatDifference
              << ", EMULATE versus RIGHT = " << emulateDifference
              << ", FAKE versus LEFT = " << fakeDifference << '\n';
    passed = false;
  }
  return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
