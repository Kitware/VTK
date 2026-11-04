// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "Private/vtkWebGPUFXAAFilter.h"
#include "vtkFXAAOptions.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLCamera.h"
#include "vtkOpenGLFXAAFilter.h"
#include "vtkOpenGLFramebufferObject.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLState.h"
#include "vtkRenderWindow.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
struct Configuration
{
  std::string Name;
  float Relative = 0.125f;
  float Hard = 0.0625f;
  float SubpixelLimit = 0.75f;
  float SubpixelThreshold = 0.25f;
  int Iterations = 12;
  bool HighQuality = true;
  vtkFXAAOptions::DebugOption Debug = vtkFXAAOptions::FXAA_NO_DEBUG;
  bool CopyConfiguration = true;
  bool Release = false;
  bool Varied = false;
};

std::uint32_t Hash(std::uint32_t value)
{
  value ^= value >> 16;
  value *= 0x7feb352du;
  value ^= value >> 15;
  value *= 0x846ca68bu;
  return value ^ (value >> 16);
}

std::vector<unsigned char> MakeInput(int width, int height, bool varied)
{
  std::vector<unsigned char> image(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y)
  {
    for (int x = 0; x < width; ++x)
    {
      auto* pixel = image.data() + 4 * (y * width + x);
      const bool triangle = x > 5 && y > 5 && 3 * x + 2 * y < width * 2;
      const bool line = std::abs(2 * x - 3 * y - 7) <= 1;
      const bool checker = x > width * 2 / 3 && y > height / 2 && ((x / 3 + y / 2) % 2);
      const bool shape = triangle != (line != checker);
      pixel[0] = shape ? 227 : 31;
      pixel[1] = shape ? 193 : 53;
      pixel[2] = shape ? 101 : 79;
      pixel[3] = static_cast<unsigned char>(32 + (x * 17 + y * 23) % 224);
      // Use independent color variation for the diagnostic fixtures.
      if (varied)
      {
        const auto seed = static_cast<std::uint32_t>(x + y * width);
        for (std::uint32_t channel = 0; channel < 3; ++channel)
        {
          pixel[channel] +=
            static_cast<unsigned char>(Hash(seed ^ (0x9e3779b9u * (channel + 1))) % 29);
        }
      }
    }
  }
  return image;
}

bool Read(vtkRenderWindow* window, int width, int height, std::vector<unsigned char>& image)
{
  vtkNew<vtkUnsignedCharArray> pixels;
  if (!window->GetRGBACharPixelData(0, 0, width - 1, height - 1, 0, pixels) ||
    pixels->GetNumberOfValues() != static_cast<vtkIdType>(width) * height * 4)
  {
    std::cerr << "Could not read the FXAA parity image.\n";
    return false;
  }
  image.assign(pixels->GetPointer(0), pixels->GetPointer(0) + pixels->GetNumberOfValues());
  return true;
}

bool OrientationTie(const std::vector<unsigned char>& input, int width, int height, int x, int y,
  const Configuration& configuration)
{
  auto luminance = [&](int i, int j)
  {
    i = std::clamp(i, 0, width - 1);
    j = std::clamp(j, 0, height - 1);
    const auto* pixel = input.data() + 4 * (j * width + i);
    return 299 * pixel[0] + 587 * pixel[1] + 114 * pixel[2];
  };
  const int c = luminance(x, y);
  const int n = luminance(x, y - 1);
  const int s = luminance(x, y + 1);
  const int w = luminance(x - 1, y);
  const int e = luminance(x + 1, y);
  const int maximum = std::max({ c, n, s, w, e });
  const int minimum = std::min({ c, n, s, w, e });
  if (maximum - minimum <
    std::max(configuration.Hard * 255000.0f, configuration.Relative * maximum))
  {
    return false;
  }
  const int nw = luminance(x - 1, y - 1);
  const int ne = luminance(x + 1, y - 1);
  const int sw = luminance(x - 1, y + 1);
  const int se = luminance(x + 1, y + 1);
  const int vertical =
    std::abs(-2 * n + nw + ne) + 2 * std::abs(-2 * c + w + e) + std::abs(-2 * s + sw + se);
  const int horizontal =
    std::abs(-2 * w + nw + sw) + 2 * std::abs(-2 * c + n + s) + std::abs(-2 * e + ne + se);
  return horizontal == vertical;
}

bool Compare(const std::vector<unsigned char>& reference, const std::vector<unsigned char>& actual,
  const std::vector<unsigned char>& input, const Configuration& configuration, int width,
  int height, std::size_t& ignoredTies)
{
  int maximum = 0;
  std::size_t maximumIndex = 0;
  std::size_t comparedChannels = 0;
  double sumSquares = 0.0;
  for (std::size_t pixel = 0; pixel < reference.size() / 4; ++pixel)
  {
    const bool orientationDiagnostic =
      (configuration.Debug >= vtkFXAAOptions::FXAA_DEBUG_EDGE_DIRECTION &&
        configuration.Debug <= vtkFXAAOptions::FXAA_DEBUG_EDGE_SAMPLE_OFFSET) ||
      configuration.Debug == vtkFXAAOptions::FXAA_DEBUG_ONLY_EDGE_AA;
    // Floating-point evaluation may choose either orientation at an exact gradient tie.
    const bool tie = orientationDiagnostic &&
      OrientationTie(input, width, height, static_cast<int>(pixel % width),
        static_cast<int>(pixel / width), configuration);
    if (tie)
    {
      ++ignoredTies;
      if (configuration.Debug == vtkFXAAOptions::FXAA_DEBUG_EDGE_DIRECTION)
      {
        auto legitimate = [&](const unsigned char* color)
        {
          auto matches = [&](int r, int g, int b)
          {
            return std::abs(static_cast<int>(color[0]) - r) <= 3 &&
              std::abs(static_cast<int>(color[1]) - g) <= 3 &&
              std::abs(static_cast<int>(color[2]) - b) <= 3;
          };
          const auto* source = input.data() + 4 * pixel;
          return matches(255, 0, 0) || matches(0, 0, 255) ||
            matches(source[0], source[1], source[2]);
        };
        if (!legitimate(reference.data() + 4 * pixel) || !legitimate(actual.data() + 4 * pixel))
        {
          std::cerr << "Invalid edge-direction diagnostic at an exact orientation tie.\n";
          return false;
        }
      }
    }
    for (std::size_t channel = 0; channel < 4; ++channel)
    {
      if (tie && channel < 3)
      {
        continue;
      }
      const std::size_t i = pixel * 4 + channel;
      const int difference = std::abs(static_cast<int>(reference[i]) - actual[i]);
      if (difference > maximum)
      {
        maximum = difference;
        maximumIndex = i;
      }
      sumSquares += difference * difference;
      ++comparedChannels;
    }
  }
  const double rms = std::sqrt(sumSquares / comparedChannels);
  if (maximum > 3 || rms > 0.75)
  {
    std::cerr << "FXAA OpenGL parity failed for " << configuration.Name << ": maximum=" << maximum
              << ", RMS=" << rms << ", at " << (maximumIndex / 4) % width << ','
              << (maximumIndex / 4) / width << " channel " << maximumIndex % 4
              << ", OpenGL=" << +reference[maximumIndex] << ", WebGPU=" << +actual[maximumIndex]
              << ".\n";
    return false;
  }
  return true;
}

}

int TestFXAAParity(int, char*[])
{
  int width = 83;
  int height = 61;
  const std::string preferences = vtkObjectFactory::GetPreferences();
  vtkObjectFactory::SetPreferences("RenderingBackend=OpenGL");
  vtkNew<vtkRenderWindow> glBase;
  auto* glWindow = vtkOpenGLRenderWindow::SafeDownCast(glBase);
  vtkObjectFactory::SetPreferences(preferences);
  if (!glWindow)
  {
    std::cerr << "Could not create the OpenGL reference window.\n";
    return EXIT_FAILURE;
  }
  vtkNew<vtkOpenGLRenderer> glRenderer;
  vtkNew<vtkOpenGLCamera> glCamera;
  glRenderer->SetActiveCamera(glCamera);
  glWindow->SetSize(width, height);
  glWindow->SetMultiSamples(0);
  glWindow->SetAlphaBitPlanes(1);
  glWindow->SetShowWindow(false);
  glWindow->SetUseOffScreenBuffers(true);
  glWindow->SetUseSRGBColorSpace(false);
  glWindow->AddRenderer(glRenderer);
  glWindow->Render();
  vtkNew<vtkOpenGLFXAAFilter> glFilter;

  vtkNew<vtkWebGPURenderWindow> gpuWindow;
  vtkNew<vtkWebGPURenderer> gpuRenderer;
  gpuWindow->SetSize(width, height);
  gpuWindow->SetMultiSamples(0);
  gpuWindow->SetAlphaBitPlanes(1);
  gpuWindow->SetShowWindow(false);
  gpuWindow->SetUseOffScreenBuffers(true);
  gpuWindow->AddRenderer(gpuRenderer);
  gpuWindow->Render();
  vtkWebGPUFXAAFilter gpuFilter;

  std::vector<Configuration> configurations = { { "default" },
    { "NVIDIA endpoints", 0.125f, 0.0625f, 0.75f, 0.25f, 12, false },
    { "short search", 0.125f, 0.0625f, 0.75f, 0.25f, 3 },
    { "long search", 0.125f, 0.0625f, 0.75f, 0.25f, 19 }, { "relative contrast", 1.0f },
    { "hard contrast", 0.125f, 0.7f }, { "no subpixel blending", 0.125f, 0.0625f, 0.0f },
    { "full subpixel blending", 0.125f, 0.0625f, 1.0f },
    { "no subpixel threshold", 0.125f, 0.0625f, 0.75f, 0.0f },
    { "high subpixel threshold", 0.125f, 0.0625f, 0.75f, 0.7f } };
  Configuration varied;
  varied.Name = "varied default";
  varied.Varied = true;
  configurations.push_back(varied);
  for (bool highQuality : { false, true })
  {
    for (int debug = vtkFXAAOptions::FXAA_DEBUG_SUBPIXEL_ALIASING;
         debug <= vtkFXAAOptions::FXAA_DEBUG_ONLY_EDGE_AA; ++debug)
    {
      Configuration configuration;
      configuration.Name =
        std::string(highQuality ? "VTK debug " : "NVIDIA debug ") + std::to_string(debug);
      configuration.HighQuality = highQuality;
      configuration.Debug = static_cast<vtkFXAAOptions::DebugOption>(debug);
      configurations.push_back(configuration);
    }
  }

  Configuration sticky;
  sticky.Name = "saved configuration";
  sticky.Hard = 1.0f;
  configurations.push_back(sticky);
  sticky.Name = "null configuration";
  sticky.CopyConfiguration = false;
  configurations.push_back(sticky);
  sticky.Name = "released null configuration";
  sticky.Release = true;
  configurations.push_back(sticky);

  vtkNew<vtkFXAAOptions> options;
  bool success = true;
  int changed = 0;
  int variedChanged = 0;
  std::size_t ignoredTies = 0;
  for (const auto& configuration : configurations)
  {
    const bool debug = configuration.Debug != vtkFXAAOptions::FXAA_NO_DEBUG;
    const bool variedInput = debug || configuration.Varied;
    const int fixtureWidth = variedInput ? 128 : 83;
    const int fixtureHeight = variedInput ? 64 : 61;
    // Exact texel steps keep diagnostic colors independent of UV rounding.
    if (width != fixtureWidth || height != fixtureHeight)
    {
      width = fixtureWidth;
      height = fixtureHeight;
      glWindow->SetSize(width, height);
      glWindow->Render();
      gpuWindow->SetSize(width, height);
      gpuWindow->Render();
    }
    auto input = MakeInput(width, height, variedInput);
    options->SetRelativeContrastThreshold(configuration.Relative);
    options->SetHardContrastThreshold(configuration.Hard);
    options->SetSubpixelBlendLimit(configuration.SubpixelLimit);
    options->SetSubpixelContrastThreshold(configuration.SubpixelThreshold);
    options->SetEndpointSearchIterations(configuration.Iterations);
    options->SetUseHighQualityEndpoints(configuration.HighQuality);
    options->SetDebugOptionValue(configuration.Debug);
    if (configuration.Release)
    {
      glWindow->MakeCurrent();
      glFilter->ReleaseGraphicsResources();
      gpuFilter.ReleaseGraphicsResources();
    }
    if (!glWindow->SetRGBACharPixelData(0, 0, width - 1, height - 1, input.data(), 0, 0) ||
      !gpuWindow->SetRGBACharPixelData(0, 0, width - 1, height - 1, input.data(), 0, 0))
    {
      std::cerr << "Could not initialize the FXAA parity input.\n";
      success = false;
      break;
    }
    std::vector<unsigned char> glInput, gpuInput;
    if (!Read(glWindow, width, height, glInput) || !Read(gpuWindow, width, height, gpuInput) ||
      glInput != input || gpuInput != input)
    {
      std::cerr << "The FXAA parity backends did not receive identical input pixels.\n";
      success = false;
      break;
    }
    glWindow->MakeCurrent();
    glWindow->GetState()->PushFramebufferBindings();
    glWindow->GetRenderFramebuffer()->Bind();
    glWindow->GetRenderFramebuffer()->ActivateBuffer(0);
    glWindow->GetState()->vtkglViewport(0, 0, width, height);
    glWindow->GetState()->vtkglScissor(0, 0, width, height);
    if (configuration.CopyConfiguration)
    {
      glFilter->UpdateConfiguration(options);
    }
    glFilter->Execute(glRenderer);
    glWindow->GetState()->PopFramebufferBindings();
    const int origin[2] = { 0, 0 };
    const int size[2] = { width, height };
    if (!gpuFilter.Execute(gpuWindow, origin, size,
          configuration.CopyConfiguration ? options.GetPointer() : nullptr))
    {
      std::cerr << "Could not execute the WebGPU parity filter.\n";
      success = false;
      break;
    }
    std::vector<unsigned char> reference, actual;
    if (!Read(glWindow, width, height, reference) || !Read(gpuWindow, width, height, actual))
    {
      success = false;
      break;
    }
    success =
      Compare(reference, actual, input, configuration, width, height, ignoredTies) && success;
    if (configuration.Name == "default" || configuration.Name == "varied default")
    {
      int localChanges = 0;
      for (std::size_t i = 0; i < actual.size(); i += 4)
      {
        localChanges += std::abs(static_cast<int>(actual[i]) - input[i]) > 2;
        if (actual[i + 3] != input[i + 3])
        {
          std::cerr << "FXAA changed the center pixel alpha.\n";
          success = false;
        }
      }
      (configuration.Varied ? variedChanged : changed) = localChanges;
    }
  }
  if (changed < 20 || variedChanged < 20)
  {
    std::cerr << "The FXAA parity input did not exercise filtering.\n";
    success = false;
  }
  glWindow->MakeCurrent();
  glFilter->ReleaseGraphicsResources();
  gpuFilter.ReleaseGraphicsResources();
  std::cout << "Compared " << configurations.size() << " FXAA configurations, with " << ignoredTies
            << " exact orientation ties in diagnostic output.\n";
  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
