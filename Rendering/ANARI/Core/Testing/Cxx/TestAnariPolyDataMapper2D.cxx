// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkActor2D.h"
#include "vtkAnariTestUtilities.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkFloatArray.h"
#include "vtkImageData.h"
#include "vtkLogger.h"
#include "vtkNew.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProperty2D.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkSmartPointer.h"
#include "vtkTexture.h"
#include "vtkTexturedActor2D.h"
#include "vtkUnsignedCharArray.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

namespace
{
constexpr int Size = 100;
using RGB = std::array<int, 3>;

// An axis-aligned quad from (x0, y0) to (x1, y1) in viewport pixels.
vtkSmartPointer<vtkPolyData> Quad(double x0, double y0, double x1, double y1)
{
  vtkNew<vtkPoints> points;
  points->InsertNextPoint(x0, y0, 0);
  points->InsertNextPoint(x1, y0, 0);
  points->InsertNextPoint(x1, y1, 0);
  points->InsertNextPoint(x0, y1, 0);
  vtkNew<vtkCellArray> polys;
  const vtkIdType ids[4] = { 0, 1, 2, 3 };
  polys->InsertNextCell(4, ids);
  vtkNew<vtkPolyData> quad;
  quad->SetPoints(points);
  quad->SetPolys(polys);
  return quad;
}

vtkSmartPointer<vtkUnsignedCharArray> Colors(std::initializer_list<RGB> colors)
{
  vtkNew<vtkUnsignedCharArray> array;
  array->SetNumberOfComponents(3);
  for (const RGB& c : colors)
  {
    array->InsertNextTuple3(c[0], c[1], c[2]);
  }
  return array;
}

void AddActor(vtkRenderer* renderer, vtkActor2D* actor, vtkPolyData* data)
{
  vtkNew<vtkPolyDataMapper2D> mapper;
  mapper->SetInputData(data);
  actor->SetMapper(mapper);
  renderer->AddViewProp(actor);
}

class Image
{
public:
  explicit Image(vtkUnsignedCharArray* rgba)
    : RGBA(rgba)
  {
  }
  RGB At(int x, int y) const
  {
    const unsigned char* p = this->RGBA->GetPointer((y * Size + x) * 4);
    return { p[0], p[1], p[2] };
  }
  int Count(const std::function<bool(const RGB&)>& match, int x0 = 0, int y0 = 0, int x1 = Size,
    int y1 = Size) const
  {
    int n = 0;
    for (int y = y0; y < y1; ++y)
    {
      for (int x = x0; x < x1; ++x)
      {
        n += match(this->At(x, y));
      }
    }
    return n;
  }

private:
  vtkUnsignedCharArray* RGBA;
};

std::function<bool(const RGB&)> Is(const RGB& c)
{
  return [c](const RGB& p) { return p == c; };
}

bool Check(bool ok, const std::string& what)
{
  if (!ok)
  {
    vtkLogF(ERROR, "%s", what.c_str());
  }
  return ok;
}
}

/**
 * vtkAnariPolyDataMapper2D draws 2D polydata into the pure-ANARI frame with
 * OpenGL's rules for non-multisampled rendering: pixel centers inside a
 * polygon are filled, cell and point colors are used as
 * vtkOpenGLPolyDataMapper2D uses them, lines and points have the property's
 * width and size, textures are sampled, drawing is clipped to the
 * renderer's viewport, and renderers are drawn in layer order.
 */
int TestAnariPolyDataMapper2D(int argc, char* argv[])
{
  bool useDebugDevice = false;
  for (int i = 0; i < argc; i++)
  {
    if (!strcmp(argv[i], "--trace"))
    {
      useDebugDevice = true;
    }
  }

  vtkNew<vtkRenderer> renderer;
  renderer->SetBackground(0, 0, 0);

  // Cell colors: a red quad covering pixels [10,30) x [10,20).
  vtkSmartPointer<vtkPolyData> cellQuad = Quad(10, 10, 30, 20);
  cellQuad->GetCellData()->SetScalars(Colors({ { 255, 0, 0 } }));
  vtkNew<vtkActor2D> cellActor;
  AddActor(renderer, cellActor, cellQuad);

  // Point colors: black on the left, white on the right of [40,80) x [10,20).
  vtkSmartPointer<vtkPolyData> pointQuad = Quad(40, 10, 80, 20);
  pointQuad->GetPointData()->SetScalars(
    Colors({ { 0, 0, 0 }, { 255, 255, 255 }, { 255, 255, 255 }, { 0, 0, 0 } }));
  vtkNew<vtkActor2D> pointActor;
  AddActor(renderer, pointActor, pointQuad);

  // A green line 3 pixels wide along y = 40 from x = 10 to 50.
  vtkNew<vtkPoints> linePoints;
  linePoints->InsertNextPoint(10, 40, 0);
  linePoints->InsertNextPoint(50, 40, 0);
  vtkNew<vtkCellArray> lines;
  const vtkIdType lineIds[2] = { 0, 1 };
  lines->InsertNextCell(2, lineIds);
  vtkNew<vtkPolyData> line;
  line->SetPoints(linePoints);
  line->SetLines(lines);
  vtkNew<vtkActor2D> lineActor;
  lineActor->GetProperty()->SetColor(0, 1, 0);
  lineActor->GetProperty()->SetLineWidth(3);
  AddActor(renderer, lineActor, line);

  // A blue point 4 pixels wide at (20, 70).
  vtkNew<vtkPoints> vertPoints;
  vertPoints->InsertNextPoint(20, 70, 0);
  vtkNew<vtkCellArray> verts;
  const vtkIdType vertId = 0;
  verts->InsertNextCell(1, &vertId);
  vtkNew<vtkPolyData> vert;
  vert->SetPoints(vertPoints);
  vert->SetVerts(verts);
  vtkNew<vtkActor2D> vertActor;
  vertActor->GetProperty()->SetColor(0, 0, 1);
  vertActor->GetProperty()->SetPointSize(4);
  AddActor(renderer, vertActor, vert);

  // Half-transparent white over the black background in [10,20) x [80,90).
  vtkSmartPointer<vtkPolyData> translucentQuad = Quad(10, 80, 20, 90);
  vtkNew<vtkActor2D> translucentActor;
  translucentActor->GetProperty()->SetColor(1, 1, 1);
  translucentActor->GetProperty()->SetOpacity(0.5);
  AddActor(renderer, translucentActor, translucentQuad);

  // A 2x2 texture (red, green / blue, white) on [60,80) x [22,42).
  vtkNew<vtkImageData> texels;
  texels->SetDimensions(2, 2, 1);
  texels->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  const unsigned char texelValues[12] = { 255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255 };
  std::memcpy(texels->GetScalarPointer(), texelValues, sizeof(texelValues));
  vtkNew<vtkTexture> texture;
  texture->SetInputData(texels);
  vtkSmartPointer<vtkPolyData> texturedQuad = Quad(60, 22, 80, 42);
  vtkNew<vtkFloatArray> tcoords;
  tcoords->SetNumberOfComponents(2);
  tcoords->InsertNextTuple2(0, 0);
  tcoords->InsertNextTuple2(1, 0);
  tcoords->InsertNextTuple2(1, 1);
  tcoords->InsertNextTuple2(0, 1);
  texturedQuad->GetPointData()->SetTCoords(tcoords);
  vtkNew<vtkTexturedActor2D> texturedActor;
  texturedActor->SetTexture(texture);
  AddActor(renderer, texturedActor, texturedQuad);

  // A layer whose viewport is the window's top-right quarter, holding a yellow
  // quad far larger than that viewport.
  vtkNew<vtkRenderer> layer;
  layer->SetLayer(1);
  layer->SetViewport(0.5, 0.5, 1.0, 1.0);
  vtkSmartPointer<vtkPolyData> bigQuad = Quad(-100, -100, 200, 200);
  vtkNew<vtkActor2D> bigActor;
  bigActor->GetProperty()->SetColor(1, 1, 0);
  AddActor(layer, bigActor, bigQuad);

  // A higher layer over the top-right corner, filled with magenta. It is added
  // to the window before layer 1 but, as under OpenGL, draws after it.
  vtkNew<vtkRenderer> topLayer;
  topLayer->SetLayer(2);
  topLayer->SetViewport(0.75, 0.75, 1.0, 1.0);
  vtkNew<vtkActor2D> topActor;
  topActor->GetProperty()->SetColor(1, 0, 1);
  AddActor(topLayer, topActor, bigQuad);

  vtkNew<vtkRenderWindow> renderWindow;
  renderWindow->SetSize(Size, Size);
  renderWindow->SetNumberOfLayers(3);
  renderWindow->AddRenderer(renderer);
  renderWindow->AddRenderer(topLayer);
  renderWindow->AddRenderer(layer);
  vtkAnariTestUtilities::SetParameterDefaults(
    renderWindow, useDebugDevice, "TestAnariPolyDataMapper2D");
  renderWindow->Render();

  vtkNew<vtkUnsignedCharArray> rgba;
  renderWindow->GetRGBACharPixelData(0, 0, Size - 1, Size - 1, 1, rgba);
  const Image image(rgba);
  const RGB red{ 255, 0, 0 }, green{ 0, 255, 0 }, blue{ 0, 0, 255 }, yellow{ 255, 255, 0 },
    magenta{ 255, 0, 255 };

  bool ok = true;
  ok &= Check(image.Count(Is(red), 0, 0, 40, 30) == 20 * 10 &&
      image.Count(Is(red), 10, 10, 30, 20) == 20 * 10,
    "cell-colored quad does not cover exactly its 20x10 pixels");

  bool increasing = true;
  for (int x = 41; x < 80; ++x)
  {
    increasing &= image.At(x, 15)[0] > image.At(x - 1, 15)[0];
  }
  ok &= Check(increasing && image.At(40, 15)[0] < 8 && image.At(79, 15)[0] > 247,
    "point colors are not interpolated from black to white across the quad");

  const int lineArea = image.Count(Is(green), 0, 30, 60, 50);
  // Rows 38-40: a line whose edges fall on pixel centers takes the pixels
  // below them, as under OpenGL.
  const int lineExact = image.Count(Is(green), 10, 38, 50, 41);
  ok &= Check(lineArea == 40 * 3 && lineExact == 40 * 3,
    "3-pixel line covers " + std::to_string(lineArea) + " pixels, " + std::to_string(lineExact) +
      " of them in [10,50) x [38,41), not exactly 40x3");

  ok &= Check(
    image.Count(Is(blue), 0, 60, 40, 80) == 4 * 4 && image.Count(Is(blue), 18, 68, 22, 72) == 4 * 4,
    "4-pixel point does not cover exactly 4x4 pixels");

  const RGB gray = image.At(15, 85);
  ok &= Check(gray[0] >= 126 && gray[0] <= 129 && gray[0] == gray[1] && gray[1] == gray[2],
    "half-transparent white over black is not mid-gray");

  ok &= Check(image.At(65, 27) == red && image.At(75, 27) == green && image.At(65, 37) == blue &&
      image.At(75, 37) == RGB{ 255, 255, 255 },
    "texture quadrants are not sampled nearest-texel");

  ok &= Check(image.Count(Is(yellow), 50, 50, 100, 100) == 50 * 50 - 25 * 25 &&
      image.Count(Is(yellow)) == 50 * 50 - 25 * 25,
    "layer drawing is not clipped to the layer's viewport");

  ok &= Check(
    image.Count(Is(magenta), 75, 75, 100, 100) == 25 * 25 && image.Count(Is(magenta)) == 25 * 25,
    "layers are not drawn in layer order");

  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
