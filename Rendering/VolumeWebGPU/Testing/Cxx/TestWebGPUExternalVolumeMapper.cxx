// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// A volume whose picture C++ code renders: a vtkWebGPUExternalVolumeMapper subclass hands back a
// half-size picture of half-transparent blue, given the depth an opaque sphere left, and the
// mapper blends it over the background and the sphere.

#include "vtkWebGPUVolumeTestHelpers.h"

#include "vtkActor.h"
#include "vtkFloatArray.h"
#include "vtkObjectFactory.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkSphereSource.h"
#include "vtkVolume.h"
#include "vtkWebGPUExternalVolumeMapper.h"

namespace
{
class BlueFog : public vtkWebGPUExternalVolumeMapper
{
public:
  static BlueFog* New();
  vtkTypeMacro(BlueFog, vtkWebGPUExternalVolumeMapper);

  int Calls = 0;
  double DepthRange[2] = { 0.0, 0.0 };

protected:
  void RenderImage(vtkRenderer* ren, vtkVolume* vtkNotUsed(vol)) override
  {
    ++this->Calls;
    if (this->GetDepth()->GetNumberOfTuples() > 0)
    {
      this->GetDepth()->GetRange(this->DepthRange);
    }
    const int width = std::max(1, ren->GetSize()[0] / 2);
    const int height = std::max(1, ren->GetSize()[1] / 2);
    vtkNew<vtkUnsignedCharArray> image;
    image->SetNumberOfComponents(4);
    image->SetNumberOfTuples(static_cast<vtkIdType>(width) * height);
    const unsigned char blue[4] = { 0, 0, 128, 128 }; // premultiplied
    for (int c = 0; c < 4; ++c)
    {
      image->FillComponent(c, blue[c]);
    }
    this->SetImage(image, width, height);
  }
};
vtkStandardNewMacro(BlueFog);

bool Near(const unsigned char* pixel, int r, int g, int b)
{
  const int tolerance = 8;
  return std::abs(pixel[0] - r) <= tolerance && std::abs(pixel[1] - g) <= tolerance &&
    std::abs(pixel[2] - b) <= tolerance;
}
}

int TestWebGPUExternalVolumeMapper(int, char*[])
{
  const int size = 64;
  vtkNew<vtkRenderWindow> window;
  window->SetSize(size, size);
  if (!vtkWebGPUVolumeTest::CheckClass(window, "vtkWebGPURenderWindow"))
  {
    return EXIT_FAILURE;
  }
  vtkNew<vtkRenderWindowInteractor> interactor;
  interactor->SetRenderWindow(window);

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0.0, 0.0, 0.0);
  window->AddRenderer(renderer);

  vtkNew<vtkSphereSource> sphere;
  sphere->SetRadius(0.5);
  vtkNew<vtkPolyDataMapper> sphereMapper;
  sphereMapper->SetInputConnection(sphere->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(sphereMapper);
  actor->GetProperty()->SetColor(1.0, 0.0, 0.0);
  actor->GetProperty()->SetAmbient(1.0);
  actor->GetProperty()->SetDiffuse(0.0);
  renderer->AddActor(actor);

  vtkNew<vtkImageData> placeholder; // the volume needs an input; the fog ignores it
  placeholder->SetDimensions(2, 2, 2);
  vtkNew<BlueFog> fog;
  fog->SetInputDataObject(placeholder);
  fog->SetBounds(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0);
  vtkNew<vtkVolume> volume;
  volume->SetMapper(fog);
  renderer->AddVolume(volume);
  renderer->ResetCamera();
  window->Render();

  if (fog->Calls != 1)
  {
    std::cerr << "RenderImage was called " << fog->Calls << " times in one render.\n";
    return EXIT_FAILURE;
  }
  if (!(fog->DepthRange[0] < 1.0 && fog->DepthRange[1] == 1.0))
  {
    std::cerr << "The depth did not have the sphere in front of the far plane: ["
              << fog->DepthRange[0] << ", " << fog->DepthRange[1] << "].\n";
    return EXIT_FAILURE;
  }
  const auto frame = vtkWebGPUVolumeTest::Capture(window);
  if (!Near(frame.At(2, 2), 0, 0, 128))
  {
    std::cerr << "The picture is not over the background.\n";
    return EXIT_FAILURE;
  }
  if (!Near(frame.At(size / 2, size / 2), 128, 0, 128))
  {
    std::cerr << "The picture is not over the sphere.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
