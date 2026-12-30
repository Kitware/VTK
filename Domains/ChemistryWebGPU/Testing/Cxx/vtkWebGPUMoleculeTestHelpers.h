// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * Shared scaffolding for the WebGPU molecule tests: a scene whose camera maps one unit of the
 * molecule to a known number of pixels, and frames read back so that a test measures what was
 * drawn instead of comparing it to a baseline image.
 */
#ifndef vtkWebGPUMoleculeTestHelpers_h
#define vtkWebGPUMoleculeTestHelpers_h

#include "vtkActor.h"
#include "vtkCamera.h"
#include "vtkMolecule.h"
#include "vtkMoleculeMapper.h"
#include "vtkNew.h"
#include "vtkProperty.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkSmartPointer.h"
#include "vtkTesting.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWebGPUMoleculeMapper.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace vtkWebGPUMoleculeTest
{
constexpr int Size = 300;
// The camera of a Scene looks down the z axis in parallel projection, at this scale.
constexpr double PixelsPerUnit = 50.0;

struct Color
{
  int R = 0;
  int G = 0;
  int B = 0;

  bool Lit() const { return this->R + this->G + this->B > 24; }
  bool Near(const Color& other, int tolerance = 6) const
  {
    return std::abs(this->R - other.R) <= tolerance && std::abs(this->G - other.G) <= tolerance &&
      std::abs(this->B - other.B) <= tolerance;
  }
};

inline std::ostream& operator<<(std::ostream& stream, const Color& color)
{
  return stream << "(" << color.R << ", " << color.G << ", " << color.B << ")";
}

/**
 * A frame, as RGB triples ordered row by row from the bottom.
 */
struct Frame
{
  std::vector<unsigned char> Pixels;

  Color At(int x, int y) const
  {
    const unsigned char* pixel = &this->Pixels[3 * (static_cast<std::size_t>(y) * Size + x)];
    return { pixel[0], pixel[1], pixel[2] };
  }
  /// The pixel that shows a point of the z = 0 plane, for the camera of a Scene.
  static int Pixel(double coordinate)
  {
    return static_cast<int>(std::floor(Size / 2 + coordinate * PixelsPerUnit));
  }
  Color AtPoint(double x, double y) const { return this->At(Pixel(x), Pixel(y)); }

  int LitInRow(int y) const
  {
    int lit = 0;
    for (int x = 0; x < Size; ++x)
    {
      lit += this->At(x, y).Lit() ? 1 : 0;
    }
    return lit;
  }
  int LitInColumn(int x) const
  {
    int lit = 0;
    for (int y = 0; y < Size; ++y)
    {
      lit += this->At(x, y).Lit() ? 1 : 0;
    }
    return lit;
  }
  /// Stretches of lit pixels in a column, which is what side by side cylinders leave.
  int RunsInColumn(int x) const
  {
    int runs = 0;
    bool lit = false;
    for (int y = 0; y < Size; ++y)
    {
      const bool now = this->At(x, y).Lit();
      runs += now && !lit ? 1 : 0;
      lit = now;
    }
    return runs;
  }
  int CountLit() const
  {
    int lit = 0;
    for (int y = 0; y < Size; ++y)
    {
      lit += this->LitInRow(y);
    }
    return lit;
  }
  /// Largest per channel difference to another frame.
  int Difference(const Frame& other) const
  {
    int largest = 0;
    for (std::size_t i = 0; i < this->Pixels.size(); ++i)
    {
      largest = std::max(
        largest, std::abs(static_cast<int>(this->Pixels[i]) - static_cast<int>(other.Pixels[i])));
    }
    return largest;
  }
};

/**
 * Counts what a test found wrong, and says what it was.
 */
struct Checks
{
  int Failures = 0;

  void operator()(bool passed, const std::string& what)
  {
    if (!passed)
    {
      std::cerr << "FAILED: " << what << "\n";
      ++this->Failures;
    }
  }
  static bool Within(double value, double expected, double tolerance)
  {
    return std::abs(value - expected) <= tolerance;
  }
};

/**
 * The impostors are a Slang program. A build without Slang draws the glyphs of
 * vtkMoleculeMapper instead, which a test that measures impostors returns
 * VTK_SKIP_RETURN_CODE for.
 */
inline bool SlangAvailable()
{
  if (vtkSlangShaderManager::IsSlangAvailable())
  {
    return true;
  }
  std::cout << "Slang is unavailable; skipping.\n";
  return false;
}

/**
 * Atoms along the y axis, the first at the origin, each bonded to the next.
 */
inline vtkSmartPointer<vtkMolecule> Chain(
  const std::vector<unsigned short>& elements, double spacing, unsigned short order = 1)
{
  auto molecule = vtkSmartPointer<vtkMolecule>::New();
  for (std::size_t i = 0; i < elements.size(); ++i)
  {
    molecule->AppendAtom(elements[i], 0.0, spacing * static_cast<double>(i), 0.0);
    if (i > 0)
    {
      molecule->AppendBond(static_cast<vtkIdType>(i - 1), static_cast<vtkIdType>(i), order);
    }
  }
  return molecule;
}

/**
 * A window with one unlit molecule, so that a pixel has the color of the atom or bond it shows.
 * Atoms have the radius of the scale factor, 0.5, whatever their element is, and bonds have a
 * radius of 0.24.
 */
struct Scene
{
  vtkNew<vtkRenderWindow> Window;
  vtkNew<vtkRenderer> Renderer;
  vtkNew<vtkActor> Actor;
  vtkNew<vtkMoleculeMapper> Mapper;

  explicit Scene(vtkMolecule* molecule)
  {
    this->Window->SetSize(Size, Size);
    this->Window->SetMultiSamples(0);
    this->Window->AddRenderer(this->Renderer);
    this->Renderer->SetBackground(0.0, 0.0, 0.0);
    this->Mapper->SetInputData(molecule);
    this->Mapper->UseBallAndStickSettings();
    this->Mapper->SetAtomicRadiusTypeToUnitRadius();
    // Whole numbers of pixels, with the outlines between the centers of the pixels: a ray
    // through a center that grazes an outline is decided by rounding.
    this->Mapper->SetAtomicRadiusScaleFactor(0.5);
    this->Mapper->SetBondRadius(0.24);
    this->Actor->SetMapper(this->Mapper);
    this->Actor->GetProperty()->LightingOff();
    this->Renderer->AddActor(this->Actor);
    this->LookDownZ();
  }

  void LookDownZ()
  {
    vtkCamera* camera = this->Renderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetFocalPoint(0.0, 0.0, 0.0);
    camera->SetPosition(0.0, 0.0, 20.0);
    camera->SetViewUp(0.0, 1.0, 0.0);
    camera->SetParallelScale(Size / (2.0 * PixelsPerUnit));
    camera->SetClippingRange(1.0, 40.0);
  }

  Frame Render()
  {
    this->Window->Render();
    vtkNew<vtkUnsignedCharArray> pixels;
    this->Window->GetPixelData(0, 0, Size - 1, Size - 1, /*front=*/1, pixels);
    Frame frame;
    frame.Pixels.assign(pixels->GetPointer(0),
      pixels->GetPointer(0) + static_cast<std::size_t>(pixels->GetNumberOfValues()));
    return frame;
  }

  /// Whether the last frame drew the molecule with impostors and not with glyphs.
  bool Impostors()
  {
    auto* mapper = vtkWebGPUMoleculeMapper::SafeDownCast(this->Mapper);
    return mapper != nullptr && mapper->GetImpostorsActive();
  }
};
}

#endif
