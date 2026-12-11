// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks vtkHexagonalBokehBlurPass against the same blur computed on the CPU from the image
// rendered without the pass, alone and inside a tone mapping pass. The blurred renderer covers part
// of the window, over another renderer, so the blur must stay inside its viewport and clamp to its
// edges.

#include "vtkActor.h"
#include "vtkCameraPass.h"
#include "vtkConeSource.h"
#include "vtkHexagonalBokehBlurPass.h"
#include "vtkImageProcessingPass.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkOpaquePass.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSequencePass.h"
#include "vtkToneMappingPass.h"
#include "vtkUnsignedCharArray.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
using Color = std::array<double, 3>;

struct Image
{
  int Width = 0;
  int Height = 0;
  std::vector<Color> Pixels;

  const Color& At(int x, int y) const { return this->Pixels[y * this->Width + x]; }
};

Image Capture(vtkRenderWindow* window, int width, int height)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, width - 1, height - 1, 0, pixels);
  Image image{ width, height, std::vector<Color>(width * height) };
  for (int i = 0; i < width * height; ++i)
  {
    for (int c = 0; c < 3; ++c)
    {
      image.Pixels[i][c] = pixels->GetValue(4 * i + c) / 255.0;
    }
  }
  return image;
}

// A linear lookup at a position in pixels, clamped to the edge.
Color Sample(const Image& image, double x, double y)
{
  x = std::clamp(x - 0.5, 0.0, image.Width - 1.0);
  y = std::clamp(y - 0.5, 0.0, image.Height - 1.0);
  const int x0 = static_cast<int>(x);
  const int y0 = static_cast<int>(y);
  const int x1 = std::min(x0 + 1, image.Width - 1);
  const int y1 = std::min(y0 + 1, image.Height - 1);
  const double fx = x - x0;
  const double fy = y - y0;
  Color color;
  for (int c = 0; c < 3; ++c)
  {
    color[c] = (1.0 - fy) * ((1.0 - fx) * image.At(x0, y0)[c] + fx * image.At(x1, y0)[c]) +
      fy * ((1.0 - fx) * image.At(x0, y1)[c] + fx * image.At(x1, y1)[c]);
  }
  return color;
}

// BlurTexture() of the shaders, in pixels.
Color Blur(const Image& image, int x, int y, double angle, float coc)
{
  const double dx = std::cos(angle);
  const double dy = std::sin(angle);
  const double startX = x + 0.5 + 0.5 * dx;
  const double startY = y + 0.5 + 0.5 * dy;
  const float step = 2.0f / std::max(coc, 8.0f);
  Color color = { 0.0, 0.0, 0.0 };
  double count = 0.0;
  for (float i = 0.0f; i < 1.0f; i += step)
  {
    const Color value = Sample(image, startX + i * coc * dx, startY + i * coc * dy);
    for (int c = 0; c < 3; ++c)
    {
      color[c] += value[c];
    }
    count += 1.0;
  }
  for (double& value : color)
  {
    value /= count;
  }
  return color;
}

Image HexagonalBokehBlur(const Image& image, float coc)
{
  const double pi = std::acos(-1.0);
  Image vertical = image;
  Image diagonal = image;
  for (int y = 0; y < image.Height; ++y)
  {
    for (int x = 0; x < image.Width; ++x)
    {
      const Color color1 = Blur(image, x, y, pi / 2.0, coc);
      const Color color2 = Blur(image, x, y, -pi / 6.0, coc);
      for (int c = 0; c < 3; ++c)
      {
        vertical.Pixels[y * image.Width + x][c] = color1[c];
        diagonal.Pixels[y * image.Width + x][c] = color1[c] + color2[c];
      }
    }
  }
  Image result = image;
  for (int y = 0; y < image.Height; ++y)
  {
    for (int x = 0; x < image.Width; ++x)
    {
      const Color color1 = Blur(vertical, x, y, -pi / 6.0, coc);
      const Color color2 = Blur(diagonal, x, y, -5.0 * pi / 6.0, coc);
      for (int c = 0; c < 3; ++c)
      {
        result.Pixels[y * image.Width + x][c] = (color1[c] + color2[c]) / 3.0;
      }
    }
  }
  return result;
}

// Largest difference over the pixels at or above `minimumY`, or to the right of `minimumX`.
double MaxDifference(const Image& a, const Image& b, int minimumX = 0, int minimumY = 0)
{
  double difference = 0.0;
  for (int y = 0; y < a.Height; ++y)
  {
    for (int x = 0; x < a.Width; ++x)
    {
      if (x < minimumX && y < minimumY)
      {
        continue;
      }
      for (int c = 0; c < 3; ++c)
      {
        difference = std::max(difference, std::abs(a.At(x, y)[c] - b.At(x, y)[c]));
      }
    }
  }
  return difference;
}
}

int TestHexagonalBokehBlurPass(int, char*[])
{
  vtkNew<vtkConeSource> cone;
  cone->SetDirection(1.0, 1.0, 0.0);
  cone->SetResolution(32);
  vtkNew<vtkPolyDataMapper> mapper;
  mapper->SetInputConnection(cone->GetOutputPort());
  vtkNew<vtkActor> actor;
  actor->SetMapper(mapper);
  actor->GetProperty()->SetColor(1.0, 0.8, 0.2);

  vtkNew<vtkRenderer> underneath;
  underneath->SetBackground(0.9, 0.9, 0.9);
  vtkNew<vtkRenderer> renderer;
  renderer->SetViewport(0.0, 0.0, 0.6, 0.7);
  renderer->SetBackground(0.2, 0.4, 0.6);
  renderer->AddActor(actor);
  renderer->ResetCamera();
  vtkNew<vtkRenderWindow> window;
  window->SetSize(300, 200);
  window->AddRenderer(underneath);
  window->AddRenderer(renderer);

  vtkNew<vtkLightsPass> lights;
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(lights);
  passes->AddItem(opaque);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> camera;
  camera->SetDelegatePass(sequence);
  vtkNew<vtkHexagonalBokehBlurPass> blur;
  // Applications hold their post-processing pass as a vtkImageProcessingPass.
  vtkImageProcessingPass* imageProcessing = blur;
  imageProcessing->SetDelegatePass(camera);
  const float coc = 16.0f;
  blur->SetCircleOfConfusionRadius(coc);

  window->Render();
  int width, height, originX, originY;
  renderer->GetTiledSizeAndOrigin(&width, &height, &originX, &originY);
  if (originX != 0 || originY != 0 || width >= 300 || height >= 200)
  {
    std::cerr << "Unexpected viewport " << originX << ", " << originY << ", " << width << "x"
              << height << std::endl;
    return EXIT_FAILURE;
  }

  bool success = true;
  const Image reference = Capture(window, 300, 200);
  Image viewportReference = Capture(window, width, height);
  const Image expected = HexagonalBokehBlur(viewportReference, coc);

  renderer->SetPass(blur);
  const Image blurred = Capture(window, width, height);
  const double blurDifference = MaxDifference(blurred, expected);
  if (blurDifference > 2.0 / 255.0)
  {
    std::cerr << "The blur differs from the CPU blur by " << blurDifference * 255.0 << " levels."
              << std::endl;
    success = false;
  }
  // The other renderer shows outside of the viewport of the blurred one.
  const double outsideDifference =
    MaxDifference(Capture(window, 300, 200), reference, width, height);
  if (outsideDifference > 1.0 / 255.0)
  {
    std::cerr << "The blur changed the window outside of its viewport by "
              << outsideDifference * 255.0 << " levels." << std::endl;
    success = false;
  }

  // Clamp tone mapping does not change colors within [0, 1], so the blur must give the same image
  // inside it. With WebGPU, the blur then resolves into the texture of the tone mapping pass.
  vtkNew<vtkToneMappingPass> toneMapping;
  toneMapping->SetToneMappingType(vtkToneMappingPass::Clamp);
  toneMapping->SetDelegatePass(blur);
  renderer->SetPass(toneMapping);
  const double chainedDifference = MaxDifference(Capture(window, width, height), expected);
  if (chainedDifference > 2.0 / 255.0)
  {
    std::cerr << "Inside a tone mapping pass, the blur differs from the CPU blur by "
              << chainedDifference * 255.0 << " levels." << std::endl;
    success = false;
  }

  toneMapping->ReleaseGraphicsResources(window);
  renderer->SetPass(nullptr);
  const double restoredDifference =
    MaxDifference(Capture(window, width, height), viewportReference);
  if (restoredDifference > 1.0 / 255.0)
  {
    std::cerr << "Without the pass again, the image differs by " << restoredDifference * 255.0
              << " levels." << std::endl;
    success = false;
  }

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
