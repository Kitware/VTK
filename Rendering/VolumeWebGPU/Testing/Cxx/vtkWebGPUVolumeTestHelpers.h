// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Shared scaffolding for the WebGPU volume tests: it pins the rendering backend, builds the
 * transfer functions the tests reuse, and reads frames back so a test can assert something about
 * what was drawn without needing a baseline image.
 */

#ifndef vtkWebGPUVolumeTestHelpers_h
#define vtkWebGPUVolumeTestHelpers_h

#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkGPUVolumeRayCastMapper.h"
#include "vtkImageData.h"
#include "vtkLight.h"
#include "vtkNew.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkRenderWindow.h"
#include "vtkRenderWindowInteractor.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkVolume.h"
#include "vtkVolumeProperty.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace vtkWebGPUVolumeTest
{

/**
 * Fail loudly when the factory handed back something other than the class under test, rather
 * than quietly passing while exercising a different backend.
 */
inline bool CheckClass(vtkObject* object, const char* expected)
{
  if (object == nullptr || std::string(object->GetClassName()) != expected)
  {
    std::cerr << "Expected a " << expected << " but got "
              << (object != nullptr ? object->GetClassName() : "nothing") << ".\n";
    return false;
  }
  return true;
}

/**
 * A frame, as RGB triples ordered row by row.
 */
struct Frame
{
  std::vector<unsigned char> Pixels;
  int Width = 0;
  int Height = 0;

  const unsigned char* At(int x, int y) const
  {
    return &this->Pixels[3 * (static_cast<std::size_t>(y) * this->Width + x)];
  }

  /// Pixels that differ from the background by more than \a tolerance per channel.
  std::size_t CountLit(const double background[3], int tolerance = 12) const
  {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 2 < this->Pixels.size(); i += 3)
    {
      bool lit = false;
      for (int c = 0; c < 3; ++c)
      {
        const int reference = static_cast<int>(background[c] * 255.0 + 0.5);
        lit = lit || std::abs(static_cast<int>(this->Pixels[i + c]) - reference) > tolerance;
      }
      count += lit ? 1 : 0;
    }
    return count;
  }
};

inline Frame Capture(vtkRenderWindow* window)
{
  Frame frame;
  const int* size = window->GetSize();
  frame.Width = size[0];
  frame.Height = size[1];

  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetPixelData(0, 0, frame.Width - 1, frame.Height - 1, /*front=*/1, pixels);
  frame.Pixels.assign(pixels->GetPointer(0),
    pixels->GetPointer(0) + static_cast<std::size_t>(pixels->GetNumberOfValues()));
  return frame;
}

/**
 * Largest per channel difference between two frames of the same size.
 */
inline int LargestDifference(const Frame& left, const Frame& right)
{
  if (left.Pixels.size() != right.Pixels.size())
  {
    return 255;
  }
  int largest = 0;
  for (std::size_t i = 0; i < left.Pixels.size(); ++i)
  {
    largest = std::max(
      largest, std::abs(static_cast<int>(left.Pixels[i]) - static_cast<int>(right.Pixels[i])));
  }
  return largest;
}

/**
 * Mean per channel difference between two frames of the same size.
 */
inline double MeanDifference(const Frame& left, const Frame& right)
{
  if (left.Pixels.size() != right.Pixels.size() || left.Pixels.empty())
  {
    return 255.0;
  }
  double total = 0.0;
  for (std::size_t i = 0; i < left.Pixels.size(); ++i)
  {
    total += std::abs(static_cast<int>(left.Pixels[i]) - static_cast<int>(right.Pixels[i]));
  }
  return total / left.Pixels.size();
}

/**
 * A property that maps \a range onto a blue to yellow ramp of growing opacity.
 */
inline vtkSmartPointer<vtkVolumeProperty> MakeProperty(
  const double range[2], const double rgb[3] = nullptr)
{
  vtkNew<vtkColorTransferFunction> color;
  if (rgb != nullptr)
  {
    color->AddRGBPoint(range[0], 0.0, 0.0, 0.0);
    color->AddRGBPoint(range[1], rgb[0], rgb[1], rgb[2]);
  }
  else
  {
    color->AddRGBPoint(range[0], 0.0, 0.1, 0.6);
    color->AddRGBPoint(0.5 * (range[0] + range[1]), 0.1, 0.9, 0.3);
    color->AddRGBPoint(range[1], 1.0, 0.8, 0.1);
  }

  vtkNew<vtkPiecewiseFunction> opacity;
  opacity->AddPoint(range[0], 0.0);
  opacity->AddPoint(0.5 * (range[0] + range[1]), 0.05);
  opacity->AddPoint(range[1], 0.6);

  vtkSmartPointer<vtkVolumeProperty> property = vtkSmartPointer<vtkVolumeProperty>::New();
  property->SetColor(color);
  property->SetScalarOpacity(opacity);
  property->SetScalarOpacityUnitDistance(2.0);
  property->SetInterpolationTypeToLinear();
  return property;
}

/**
 * A ball that hangs over a slab, for the tests that ask where a shadow falls. The volume is 64
 * voxels of unit spacing each way. The slab lies across x and z with its top at y = 14, and the
 * ball of radius 8 is centred 20 above that, at (32, 34, 32). The scalars are \a slab in the slab,
 * \a ball in the ball and 0 elsewhere, so either shape is left out by giving it 0.
 */
inline vtkSmartPointer<vtkImageData> BallOverSlab(unsigned char slab = 60, unsigned char ball = 255)
{
  const int size = 64;
  vtkSmartPointer<vtkImageData> image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(size, size, size);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  auto* scalars = vtkUnsignedCharArray::SafeDownCast(image->GetPointData()->GetScalars());
  vtkIdType index = 0;
  for (int z = 0; z < size; ++z)
  {
    for (int y = 0; y < size; ++y)
    {
      for (int x = 0; x < size; ++x, ++index)
      {
        const double away[3] = { x - 32.0, y - 34.0, z - 32.0 };
        const bool inBall = away[0] * away[0] + away[1] * away[1] + away[2] * away[2] <= 64.0;
        const bool inSlab = y >= 8 && y <= 14 && x >= 2 && x <= 61 && z >= 2 && z <= 61;
        scalars->SetValue(index, inBall ? ball : (inSlab ? slab : 0));
      }
    }
  }
  return image;
}

/**
 * How bright the frame is around where \a renderer draws the point \a world: the mean of the
 * channels over the pixels within \a reach of it.
 */
inline double BrightnessAt(
  const Frame& frame, vtkRenderer* renderer, const double world[3], int reach = 2)
{
  renderer->SetWorldPoint(world[0], world[1], world[2], 1.0);
  renderer->WorldToDisplay();
  const double* display = renderer->GetDisplayPoint();
  const int centre[2] = { static_cast<int>(display[0] + 0.5), static_cast<int>(display[1] + 0.5) };
  double total = 0.0;
  int count = 0;
  for (int y = centre[1] - reach; y <= centre[1] + reach; ++y)
  {
    for (int x = centre[0] - reach; x <= centre[0] + reach; ++x)
    {
      if (x < 0 || y < 0 || x >= frame.Width || y >= frame.Height)
      {
        continue;
      }
      const unsigned char* pixel = frame.At(x, y);
      total += (pixel[0] + pixel[1] + pixel[2]) / 3.0;
      ++count;
    }
  }
  return count > 0 ? total / count : 0.0;
}

/**
 * BallOverSlab() seen from above and lit from the side by one light, with what it takes to ask
 * whether the ball's shadow is where it should be. The volume is shaded, lets the light of the
 * volumetric model reach all the way, and is a little see through, so that scalars which are let
 * through altogether leave next to nothing in the way.
 */
struct ShadowScene
{
  /// Where the ball is, and two places on top of the slab, either side of the ball as the camera
  /// sees it. A light that comes down at half a right angle from the side of Right puts the
  /// ball's shadow on Left, and the other way around.
  static constexpr double Ball[3] = { 32.0, 34.0, 32.0 };
  static constexpr double Left[3] = { 14.0, 14.0, 32.0 };
  static constexpr double Right[3] = { 50.0, 14.0, 32.0 };
  /// A shadow leaves less than this share of the light, and no shadow leaves more than that one.
  static constexpr double Dark = 0.4;
  static constexpr double Even = 0.8;

  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderWindowInteractor> Interactor;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkGPUVolumeRayCastMapper> Mapper;
  vtkNew<vtkVolume> Volume;
  vtkNew<vtkPiecewiseFunction> Opacity;
  vtkNew<vtkLight> Light;
  int Result = EXIT_SUCCESS;

  ShadowScene()
  {
    this->Mapper->SetInputData(BallOverSlab());
    // Jitter would move the samples between the frames that are compared.
    this->Mapper->UseJitteringOff();
    this->Mapper->SetGlobalIlluminationReach(1.0);

    vtkNew<vtkColorTransferFunction> color;
    color->AddRGBPoint(0.0, 0.9, 0.85, 0.7);
    color->AddRGBPoint(255.0, 0.9, 0.85, 0.7);
    this->SolidBall();
    vtkNew<vtkVolumeProperty> property;
    property->SetColor(color);
    property->SetScalarOpacity(this->Opacity);
    property->SetScalarOpacityUnitDistance(1.0);
    property->SetInterpolationTypeToLinear();
    property->ShadeOn();
    property->SetAmbient(0.0);
    property->SetDiffuse(1.0);
    property->SetSpecular(0.0);
    this->Volume->SetMapper(this->Mapper);
    this->Volume->SetProperty(property);

    this->Renderer->SetBackground(0.05, 0.05, 0.08);
    this->Renderer->AddVolume(this->Volume);
    this->Renderer->AutomaticLightCreationOff();
    this->Light->SetLightTypeToSceneLight();
    this->Renderer->AddLight(this->Light);
    this->LightFrom(Right);

    this->Window->SetSize(300, 300);
    this->Window->SetMultiSamples(0);
    this->Window->AddRenderer(this->Renderer);
    this->Interactor->SetRenderWindow(this->Window);

    vtkCamera* camera = this->Renderer->GetActiveCamera();
    camera->SetFocalPoint(31.5, 11.0, 31.5);
    camera->SetPosition(31.5, 250.0, 31.5);
    camera->SetViewUp(0.0, 0.0, 1.0);
    this->Renderer->ResetCameraClippingRange();
  }

  /// The slab and the ball let through as little as each other.
  void SolidBall()
  {
    this->Opacity->RemoveAllPoints();
    this->Opacity->AddPoint(0.0, 0.0);
    this->Opacity->AddPoint(20.0, 0.0);
    this->Opacity->AddPoint(50.0, 0.3);
    this->Opacity->AddPoint(255.0, 0.3);
  }

  /// The scalars of the ball are let through, which leaves a thin shell where they meet none.
  void ClearBall()
  {
    this->Opacity->RemoveAllPoints();
    this->Opacity->AddPoint(0.0, 0.0);
    this->Opacity->AddPoint(20.0, 0.0);
    this->Opacity->AddPoint(50.0, 0.3);
    this->Opacity->AddPoint(70.0, 0.3);
    this->Opacity->AddPoint(90.0, 0.0);
    this->Opacity->AddPoint(255.0, 0.0);
  }

  /// Rays that come down at half a right angle from over the given place, through the ball.
  void LightFrom(const double side[3])
  {
    const double across = side[0] > Ball[0] ? 100.0 : -100.0;
    this->Light->SetPositional(false);
    this->Light->SetPosition(Ball[0] + across, Ball[1] + 100.0, Ball[2]);
    this->Light->SetFocalPoint(Ball[0], Ball[1], Ball[2]);
  }

  /// How much of the light that the other place gets reaches the given one.
  double Share(const double place[3])
  {
    this->Window->Render();
    const auto frame = Capture(this->Window);
    const double* other = place == Left ? Right : Left;
    const double lit = BrightnessAt(frame, this->Renderer, other);
    return lit > 0.0 ? BrightnessAt(frame, this->Renderer, place) / lit : 1.0;
  }

  /// How bright the given place is drawn.
  double Brightness(const double place[3])
  {
    this->Window->Render();
    return BrightnessAt(Capture(this->Window), this->Renderer, place);
  }

  void Expect(bool holds, const std::string& what, double value)
  {
    std::cout << (holds ? "ok: " : "FAILED: ") << what << " (" << value << ")\n";
    if (!holds)
    {
      this->Result = EXIT_FAILURE;
    }
  }
  void ExpectShadow(const double place[3], const std::string& what)
  {
    const double share = this->Share(place);
    this->Expect(share < Dark, what + ": the ball shadows the slab", share);
  }
  void ExpectNoShadow(const double place[3], const std::string& what)
  {
    const double share = this->Share(place);
    this->Expect(share > Even && share < 1.0 / Even, what + ": nothing shadows the slab", share);
  }
};

} // namespace vtkWebGPUVolumeTest

#endif
// VTK-HeaderTest-Exclude: vtkWebGPUVolumeTestHelpers.h
