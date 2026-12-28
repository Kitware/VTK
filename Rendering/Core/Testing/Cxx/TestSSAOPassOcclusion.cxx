// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

// Checks vtkSSAOPass and vtkRenderer::UseSSAO on a floor and a wall that meet in a corner, against
// the image rendered without ambient occlusion: the corner darkens, the open surfaces and the
// background do not, with blur too except along OpenGL silhouettes, and an intensity scale of zero
// leaves the image unchanged. The occluded renderer covers part of the window, over another
// renderer, so the pass must stay inside its viewport, and it must report the props its delegate
// rendered. Then two renderers share one pass, which must occlude each as a pass of its own would,
// the occluded renderer is drawn over another, whose colors it must keep where it draws nothing,
// FXAA must still draw the overlays, and the pass must release a delegate it no longer has.

#include "vtkActor.h"
#include "vtkActor2D.h"
#include "vtkCamera.h"
#include "vtkCameraPass.h"
#include "vtkCellArray.h"
#include "vtkCoordinate.h"
#include "vtkImageProcessingPass.h"
#include "vtkLightsPass.h"
#include "vtkNew.h"
#include "vtkOpaquePass.h"
#include "vtkPlaneSource.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty.h"
#include "vtkProperty2D.h"
#include "vtkRenderPassCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSSAOPass.h"
#include "vtkSequencePass.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWeakPointer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace
{
constexpr int WindowWidth = 300;
constexpr int WindowHeight = 240;

struct Image
{
  std::vector<unsigned char> Pixels;

  double Luminance(int x, int y) const
  {
    const unsigned char* p = &this->Pixels[4 * (y * WindowWidth + x)];
    return (p[0] + p[1] + p[2]) / (3.0 * 255.0);
  }
};

Image Capture(vtkRenderWindow* window)
{
  window->Render();
  vtkNew<vtkUnsignedCharArray> pixels;
  window->GetRGBACharPixelData(0, 0, WindowWidth - 1, WindowHeight - 1, 0, pixels);
  Image image;
  image.Pixels.assign(
    pixels->GetPointer(0), pixels->GetPointer(0) + 4 * WindowWidth * WindowHeight);
  return image;
}

void ToDisplay(vtkRenderer* renderer, double x, double y, double z, int& px, int& py)
{
  renderer->SetWorldPoint(x, y, z, 1.0);
  renderer->WorldToDisplay();
  double display[3];
  renderer->GetDisplayPoint(display);
  px = static_cast<int>(display[0]);
  py = static_cast<int>(display[1]);
}

// The mean ratio of the luminance of an image to that of the reference, around a point.
double Ratio(
  vtkRenderer* renderer, const Image& image, const Image& reference, double x, double y, double z)
{
  int px, py;
  ToDisplay(renderer, x, y, z, px, py);
  double sum = 0.0;
  double referenceSum = 0.0;
  for (int j = py - 2; j <= py + 2; ++j)
  {
    for (int i = px - 2; i <= px + 2; ++i)
    {
      sum += image.Luminance(i, j);
      referenceSum += reference.Luminance(i, j);
    }
  }
  return referenceSum > 0.0 ? sum / referenceSum : 0.0;
}

// The number of pixels that differ noticeably, by more than 4 levels.
int CountDifferentPixels(const Image& a, const Image& b)
{
  int count = 0;
  for (int i = 0; i < WindowWidth * WindowHeight; ++i)
  {
    bool different = false;
    for (int c = 0; c < 3; ++c)
    {
      different |= std::abs(a.Pixels[4 * i + c] - b.Pixels[4 * i + c]) > 4;
    }
    count += different;
  }
  return count;
}

int MaxDifference(const Image& a, const Image& b, const std::vector<bool>& mask, bool inMask)
{
  int difference = 0;
  for (std::size_t i = 0; i < mask.size(); ++i)
  {
    if (mask[i] != inMask)
    {
      continue;
    }
    for (int c = 0; c < 3; ++c)
    {
      difference = std::max(difference, std::abs(a.Pixels[4 * i + c] - b.Pixels[4 * i + c]));
    }
  }
  return difference;
}

// The corner darkens, to about 0.7 of its luminance. The open floor and wall do not, but some
// OpenGL drivers darken the floor slightly, to 0.93.
bool CheckOcclusion(
  vtkRenderer* renderer, const Image& image, const Image& reference, const std::string& label)
{
  bool success = true;
  const double corner = Ratio(renderer, image, reference, 0.0, 0.03, 0.03);
  if (corner > 0.85)
  {
    std::cerr << label << ": the corner is not occluded, its luminance ratio is " << corner
              << ".\n";
    success = false;
  }
  const double floor = Ratio(renderer, image, reference, 0.0, 0.0, 1.5);
  const double wall = Ratio(renderer, image, reference, 0.0, 1.5, 0.0);
  if (floor < 0.9 || wall < 0.9)
  {
    std::cerr << label << ": open surfaces are occluded, their luminance ratios are " << floor
              << " (floor) and " << wall << " (wall).\n";
    success = false;
  }
  return success;
}

void AddCorner(vtkRenderer* renderer, double cameraX)
{
  vtkNew<vtkPlaneSource> floorSource;
  floorSource->SetOrigin(-1.0, 0.0, 2.0);
  floorSource->SetPoint1(1.0, 0.0, 2.0);
  floorSource->SetPoint2(-1.0, 0.0, 0.0);
  floorSource->SetResolution(16, 16);
  vtkNew<vtkPlaneSource> wallSource;
  wallSource->SetOrigin(-1.0, 0.0, 0.0);
  wallSource->SetPoint1(1.0, 0.0, 0.0);
  wallSource->SetPoint2(-1.0, 2.0, 0.0);
  wallSource->SetResolution(16, 16);
  for (vtkPlaneSource* source : { floorSource.Get(), wallSource.Get() })
  {
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputConnection(source->GetOutputPort());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    actor->GetProperty()->SetAmbient(0.3);
    actor->GetProperty()->SetDiffuse(0.7);
    renderer->AddActor(actor);
  }
  vtkCamera* camera = renderer->GetActiveCamera();
  camera->SetPosition(cameraX, 2.2, 4.2);
  camera->SetFocalPoint(0.0, 0.6, 0.6);
  camera->SetViewUp(0.0, 1.0, 0.0);
  renderer->ResetCameraClippingRange();
}

// The passes that draw the geometry, with an SSAO pass over them if given one.
vtkSmartPointer<vtkRenderPass> MakePasses(vtkSSAOPass* ssao = nullptr)
{
  vtkNew<vtkLightsPass> lights;
  vtkNew<vtkOpaquePass> opaque;
  vtkNew<vtkRenderPassCollection> passes;
  passes->AddItem(lights);
  passes->AddItem(opaque);
  vtkNew<vtkSequencePass> sequence;
  sequence->SetPasses(passes);
  vtkNew<vtkCameraPass> cameraPass;
  cameraPass->SetDelegatePass(sequence);
  if (!ssao)
  {
    return cameraPass;
  }
  vtkImageProcessingPass* imageProcessing = ssao;
  imageProcessing->SetDelegatePass(cameraPass);
  return ssao;
}

void Configure(vtkSSAOPass* ssao)
{
  ssao->SetRadius(0.3);
  ssao->SetBias(0.01);
  ssao->SetKernelSize(64);
  ssao->BlurOff();
}

// The pixels of an image that differ from the given background colors.
std::vector<bool> Geometry(const Image& image, std::initializer_list<std::array<int, 3>> colors)
{
  std::vector<bool> geometry(WindowWidth * WindowHeight);
  for (int i = 0; i < WindowWidth * WindowHeight; ++i)
  {
    const unsigned char* p = &image.Pixels[4 * i];
    bool background = false;
    for (const auto& color : colors)
    {
      background |= std::abs(p[0] - color[0]) <= 1 && std::abs(p[1] - color[1]) <= 1 &&
        std::abs(p[2] - color[2]) <= 1;
    }
    geometry[i] = !background;
  }
  return geometry;
}

bool CheckBackground(const Image& image, const Image& reference, const std::vector<bool>& geometry,
  const std::string& label)
{
  const int difference = MaxDifference(image, reference, geometry, false);
  if (difference > 1)
  {
    std::cerr << label << " changed the background by " << difference << " levels.\n";
    return false;
  }
  return true;
}

bool CheckProps(int rendered, const std::string& label)
{
  if (rendered != 2)
  {
    std::cerr << label << " reports " << rendered << " rendered props rather than 2.\n";
    return false;
  }
  return true;
}

void UseSSAO(vtkRenderer* renderer)
{
  renderer->UseSSAOOn();
  renderer->SetSSAORadius(0.3);
  renderer->SetSSAOBias(0.01);
  renderer->SetSSAOKernelSize(64);
  renderer->SSAOBlurOff();
}
}

int TestSSAOPassOcclusion(int, char*[])
{
  vtkNew<vtkRenderer> underneath;
  underneath->SetBackground(0.9, 0.9, 0.9);
  vtkNew<vtkRenderer> renderer;
  renderer->SetViewport(0.15, 0.1, 1.0, 1.0);
  renderer->SetBackground(0.2, 0.3, 0.4);
  AddCorner(renderer, 1.6);

  vtkNew<vtkRenderWindow> window;
  window->SetSize(WindowWidth, WindowHeight);
  window->AddRenderer(underneath);
  window->AddRenderer(renderer);

  vtkNew<vtkSSAOPass> ssao;
  vtkSmartPointer<vtkRenderPass> ssaoPasses = MakePasses(ssao);
  Configure(ssao);

  // The reference: the same passes without ambient occlusion.
  renderer->SetPass(MakePasses());
  const Image reference = Capture(window);
  renderer->SetPass(nullptr);
  const Image plain = Capture(window);

  const std::vector<bool> geometry = Geometry(reference, { { 51, 77, 102 }, { 230, 230, 230 } });
  int cornerX, cornerY;
  ToDisplay(renderer, 0.0, 0.03, 0.03, cornerX, cornerY);
  if (!geometry[cornerY * WindowWidth + cornerX])
  {
    std::cerr << "The corner is not in view at " << cornerX << ", " << cornerY << ".\n";
    return EXIT_FAILURE;
  }

  bool success = true;
  renderer->SetPass(ssao);
  for (int frame = 0; frame < 2; ++frame)
  {
    const Image occluded = Capture(window);
    success &= CheckOcclusion(renderer, occluded, reference, "vtkSSAOPass");
    success &= CheckBackground(occluded, reference, geometry, "vtkSSAOPass");
    success &= CheckProps(ssao->GetNumberOfRenderedProps(), "vtkSSAOPass");
  }

  ssao->BlurOn();
  const Image blurred = Capture(window);
  success &= CheckOcclusion(renderer, blurred, reference, "vtkSSAOPass with blur");
  // The blur of the OpenGL implementation also spreads the occlusion of the geometry over the
  // background next to it.
  if (std::string(ssao->GetClassName()) != "vtkOpenGLSSAOPass")
  {
    success &= CheckBackground(blurred, reference, geometry, "vtkSSAOPass with blur");
  }
  ssao->BlurOff();

  ssao->SetIntensityScale(0.0);
  const int unscaledDifference =
    MaxDifference(Capture(window), reference, std::vector<bool>(geometry.size(), true), true);
  if (unscaledDifference > 2)
  {
    std::cerr << "vtkSSAOPass with an intensity scale of 0 changed the image by "
              << unscaledDifference << " levels.\n";
    success = false;
  }
  ssao->SetIntensityScale(1.0);

  // The SSAO of the renderer itself, without a render pass.
  renderer->SetPass(nullptr);
  UseSSAO(renderer);
  for (int frame = 0; frame < 2; ++frame)
  {
    const Image useSSAO = Capture(window);
    success &= CheckOcclusion(renderer, useSSAO, plain, "vtkRenderer::UseSSAO");
    success &= CheckBackground(useSSAO, plain, geometry, "vtkRenderer::UseSSAO");
    success &= CheckProps(renderer->GetNumberOfPropsRendered(), "vtkRenderer::UseSSAO");
  }
  renderer->UseSSAOOff();

  // Two renderers, seen from different sides, share one pass: each must be occluded as with a
  // pass of its own.
  window->RemoveRenderer(underneath);
  window->RemoveRenderer(renderer);
  vtkNew<vtkRenderer> left;
  left->SetViewport(0.0, 0.0, 0.5, 1.0);
  AddCorner(left, -1.6);
  vtkNew<vtkRenderer> right;
  right->SetViewport(0.5, 0.0, 1.0, 1.0);
  AddCorner(right, 1.6);
  for (vtkRenderer* side : { left.Get(), right.Get() })
  {
    side->SetBackground(0.2, 0.3, 0.4);
    window->AddRenderer(side);
  }
  vtkNew<vtkSSAOPass> leftSSAO;
  vtkNew<vtkSSAOPass> rightSSAO;
  left->SetPass(MakePasses(leftSSAO));
  right->SetPass(MakePasses(rightSSAO));
  Configure(leftSSAO);
  Configure(rightSSAO);
  const Image separate = Capture(window);
  left->SetPass(ssao);
  right->SetPass(ssao);
  // Count pixels rather than require the same image, which some OpenGL drivers do not draw.
  // Occluding one renderer with a camera 1 degree off, or not at all, changes over 1% of them.
  for (int frame = 0; frame < 2; ++frame)
  {
    const int sharedDifference = CountDifferentPixels(Capture(window), separate);
    if (sharedDifference > WindowWidth * WindowHeight / 200)
    {
      std::cerr << "A vtkSSAOPass shared by two renderers differs from a pass for each in "
                << sharedDifference << " pixels.\n";
      success = false;
    }
  }
  leftSSAO->ReleaseGraphicsResources(window);
  rightSSAO->ReleaseGraphicsResources(window);

  // The occluded renderer is drawn over another, as a layer above it and then on the same layer
  // with Erase off: where it draws nothing, the colors below show through.
  window->RemoveRenderer(left);
  window->RemoveRenderer(right);
  vtkNew<vtkRenderer> below;
  below->SetBackground(0.9, 0.3, 0.2);
  vtkNew<vtkRenderer> over;
  AddCorner(over, 1.6);
  window->SetNumberOfLayers(2);
  window->AddRenderer(below);
  window->AddRenderer(over);
  for (const std::string how : { "in a layer", "with Erase off" })
  {
    over->UseSSAOOff();
    if (how == "in a layer")
    {
      over->SetLayer(1);
    }
    else
    {
      over->SetLayer(0);
      over->EraseOff();
    }
    over->SetPass(MakePasses());
    const Image overReference = Capture(window);
    const std::vector<bool> overGeometry = Geometry(overReference, { { 230, 77, 51 } });
    over->SetPass(ssao);
    const Image overSSAO = Capture(window);
    success &= CheckOcclusion(over, overSSAO, overReference, "vtkSSAOPass " + how);
    success &= CheckBackground(overSSAO, overReference, overGeometry, "vtkSSAOPass " + how);
    over->SetPass(nullptr);
    const Image overPlain = Capture(window);
    UseSSAO(over);
    const Image overUseSSAO = Capture(window);
    success &= CheckOcclusion(over, overUseSSAO, overPlain, "vtkRenderer::UseSSAO " + how);
    success &= CheckBackground(overUseSSAO, overPlain, overGeometry, "vtkRenderer::UseSSAO " + how);
  }

  // With FXAA too, which draws the overlays after the rest of the frame.
  window->RemoveRenderer(below);
  window->RemoveRenderer(over);
  window->SetNumberOfLayers(1);
  window->AddRenderer(renderer);
  vtkNew<vtkPoints> squarePoints;
  squarePoints->InsertNextPoint(60.0, 200.0, 0.0);
  squarePoints->InsertNextPoint(80.0, 200.0, 0.0);
  squarePoints->InsertNextPoint(80.0, 220.0, 0.0);
  squarePoints->InsertNextPoint(60.0, 220.0, 0.0);
  vtkNew<vtkCellArray> squareCells;
  const vtkIdType squareIds[4] = { 0, 1, 2, 3 };
  squareCells->InsertNextCell(4, squareIds);
  vtkNew<vtkPolyData> square;
  square->SetPoints(squarePoints);
  square->SetPolys(squareCells);
  vtkNew<vtkCoordinate> display;
  display->SetCoordinateSystemToDisplay();
  vtkNew<vtkPolyDataMapper2D> squareMapper;
  squareMapper->SetInputData(square);
  squareMapper->SetTransformCoordinate(display);
  vtkNew<vtkActor2D> overlay;
  overlay->SetMapper(squareMapper);
  overlay->GetProperty()->SetColor(0.0, 1.0, 0.0);
  renderer->AddViewProp(overlay);
  UseSSAO(renderer);
  renderer->UseFXAAOn();
  const Image antialiased = Capture(window);
  success &= CheckOcclusion(renderer, antialiased, plain, "vtkRenderer::UseSSAO with FXAA");
  const unsigned char* green = &antialiased.Pixels[4 * (210 * WindowWidth + 70)];
  if (green[0] > 2 || green[1] < 253 || green[2] > 2)
  {
    std::cerr << "vtkRenderer::UseSSAO with FXAA draws the overlay as " << int(green[0]) << ", "
              << int(green[1]) << ", " << int(green[2]) << " rather than green.\n";
    success = false;
  }

  // vtkRenderer::UseSSAO occludes the opaque geometry only: a translucent surface in front of the
  // occluded corner is blended over it, not darkened with it.
  {
    renderer->UseFXAAOff();
    const Image opaqueOnly = Capture(window);
    double eye[3];
    renderer->GetActiveCamera()->GetPosition(eye);
    const double corner[3] = { 0.0, 0.03, 0.03 };
    const double toEye[3] = { eye[0] - corner[0], eye[1] - corner[1], eye[2] - corner[2] };
    vtkNew<vtkPlaneSource> veilSource;
    veilSource->SetOrigin(-0.2, -0.2, 0.0);
    veilSource->SetPoint1(0.2, -0.2, 0.0);
    veilSource->SetPoint2(-0.2, 0.2, 0.0);
    veilSource->SetCenter(
      corner[0] + 0.2 * toEye[0], corner[1] + 0.2 * toEye[1], corner[2] + 0.2 * toEye[2]);
    veilSource->SetNormal(toEye[0], toEye[1], toEye[2]);
    vtkNew<vtkPolyDataMapper> veilMapper;
    veilMapper->SetInputConnection(veilSource->GetOutputPort());
    vtkNew<vtkActor> veil;
    veil->SetMapper(veilMapper);
    const double veilColor[3] = { 1.0, 0.8, 0.2 };
    veil->GetProperty()->SetColor(veilColor[0], veilColor[1], veilColor[2]);
    veil->GetProperty()->SetOpacity(0.5);
    veil->GetProperty()->LightingOff();
    renderer->AddActor(veil);
    const Image veiled = Capture(window);
    renderer->RemoveActor(veil);
    int difference = 0;
    for (int j = cornerY - 2; j <= cornerY + 2; ++j)
    {
      for (int i = cornerX - 2; i <= cornerX + 2; ++i)
      {
        const unsigned char* opaque = &opaqueOnly.Pixels[4 * (j * WindowWidth + i)];
        const unsigned char* p = &veiled.Pixels[4 * (j * WindowWidth + i)];
        for (int c = 0; c < 3; ++c)
        {
          const double expected = 0.5 * 255.0 * veilColor[c] + 0.5 * opaque[c];
          difference = std::max(difference, static_cast<int>(std::abs(p[c] - expected)));
        }
      }
    }
    if (difference > 4)
    {
      std::cerr << "vtkRenderer::UseSSAO changes a translucent surface over the corner by "
                << difference << " levels.\n";
      success = false;
    }
  }

  // Overlays are drawn over the occlusion rather than occluded by the geometry behind them.
  squarePoints->SetPoint(0, cornerX - 12.0, cornerY - 12.0, 0.0);
  squarePoints->SetPoint(1, cornerX + 12.0, cornerY - 12.0, 0.0);
  squarePoints->SetPoint(2, cornerX + 12.0, cornerY + 12.0, 0.0);
  squarePoints->SetPoint(3, cornerX - 12.0, cornerY + 12.0, 0.0);
  squarePoints->Modified();
  for (const bool fxaa : { false, true })
  {
    renderer->SetUseFXAA(fxaa);
    const Image covered = Capture(window);
    int occludedPixels = 0;
    for (int j = cornerY - 9; j <= cornerY + 9; ++j)
    {
      for (int i = cornerX - 9; i <= cornerX + 9; ++i)
      {
        const unsigned char* p = &covered.Pixels[4 * (j * WindowWidth + i)];
        occludedPixels += p[0] > 2 || p[1] < 253 || p[2] > 2;
      }
    }
    if (occludedPixels > 0)
    {
      std::cerr << "vtkRenderer::UseSSAO with FXAA " << (fxaa ? "on" : "off") << " darkens "
                << occludedPixels << " pixels of an overlay over the occluded corner.\n";
      success = false;
    }
  }

  ssao->ReleaseGraphicsResources(window);

  // The pass releases its delegate when it is replaced.
  vtkWeakPointer<vtkRenderPass> delegate = ssao->GetDelegatePass();
  ssao->SetDelegatePass(nullptr);
  if (delegate)
  {
    std::cerr << "vtkSSAOPass keeps its previous delegate alive.\n";
    success = false;
  }

  return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
