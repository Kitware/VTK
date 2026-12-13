// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariPolyDataMapper2D.h"

#include "Private/vtkAnariOverlayAdapter.h"
#include "Private/vtkAnariOverlayCanvas.h"
#include "vtkActor2D.h"
#include "vtkAnariRenderWindow.h"
#include "vtkCellArray.h"
#include "vtkCellArrayIterator.h"
#include "vtkCoordinate.h"
#include "vtkDataArray.h"
#include "vtkImageData.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkProperty2D.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"
#include "vtkViewport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
namespace vo = vtkAnariOverlays;

struct Vertex
{
  float X = 0.f; // logical window pixels, y up
  float Y = 0.f;
};

vo::RGBAColor Mix(const vo::RGBAColor& a, const vo::RGBAColor& b, const vo::RGBAColor& c, float w0,
  float w1, float w2)
{
  return { a.R * w0 + b.R * w1 + c.R * w2, a.G * w0 + b.G * w1 + c.G * w2,
    a.B * w0 + b.B * w1 + c.B * w2, a.A * w0 + b.A * w1 + c.A * w2 };
}

vo::RGBAColor Modulate(const vo::RGBAColor& a, const vo::RGBAColor& b)
{
  return { a.R * b.R, a.G * b.G, a.B * b.B, a.A * b.A };
}

// Texture lookup into an unsigned char image of 1-4 components, nearest or
// bilinear like vtkTexture::Interpolate, clamped to the edges.
class TextureSampler
{
public:
  explicit TextureSampler(vtkTexture* texture)
  {
    vtkImageData* image = texture ? texture->GetInput() : nullptr;
    if (!image || !image->GetPointData()->GetScalars() ||
      image->GetScalarType() != VTK_UNSIGNED_CHAR)
    {
      return;
    }
    int dims[3];
    image->GetDimensions(dims);
    const int components = image->GetNumberOfScalarComponents();
    if (dims[0] <= 0 || dims[1] <= 0 || dims[2] != 1 || components < 1 || components > 4)
    {
      return;
    }
    this->Data = static_cast<const unsigned char*>(image->GetScalarPointer());
    this->Width = dims[0];
    this->Height = dims[1];
    this->Components = components;
    this->Interpolate = texture->GetInterpolate() != 0;
  }

  bool IsValid() const { return this->Data != nullptr; }

  vo::RGBAColor Sample(float u, float v) const
  {
    const float x = u * this->Width;
    const float y = v * this->Height;
    if (!this->Interpolate)
    {
      return this->Texel(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
    }
    const float fx = x - 0.5f;
    const float fy = y - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - x0;
    const float ty = fy - y0;
    const vo::RGBAColor bottom =
      Mix(this->Texel(x0, y0), this->Texel(x0 + 1, y0), {}, 1.f - tx, tx, 0.f);
    const vo::RGBAColor top =
      Mix(this->Texel(x0, y0 + 1), this->Texel(x0 + 1, y0 + 1), {}, 1.f - tx, tx, 0.f);
    return Mix(bottom, top, {}, 1.f - ty, ty, 0.f);
  }

private:
  vo::RGBAColor Texel(int x, int y) const
  {
    x = std::clamp(x, 0, this->Width - 1);
    y = std::clamp(y, 0, this->Height - 1);
    const unsigned char* t =
      this->Data + (static_cast<std::size_t>(y) * this->Width + x) * this->Components;
    switch (this->Components)
    {
      case 1:
        return { t[0] / 255.f, t[0] / 255.f, t[0] / 255.f, 1.f };
      case 2:
        return { t[0] / 255.f, t[0] / 255.f, t[0] / 255.f, t[1] / 255.f };
      case 3:
        return { t[0] / 255.f, t[1] / 255.f, t[2] / 255.f, 1.f };
      default:
        return { t[0] / 255.f, t[1] / 255.f, t[2] / 255.f, t[3] / 255.f };
    }
  }

  const unsigned char* Data = nullptr;
  int Width = 0;
  int Height = 0;
  int Components = 0;
  bool Interpolate = false;
};

// Fills the pixels whose centers fall inside the triangle. A center exactly
// on an edge belongs to the triangle when that is a bottom or left edge: the
// top-left rule of rasterizers, whose framebuffer rows run top down, in VTK's
// bottom-up window coordinates. Triangles sharing an edge then cover each
// pixel once, and the result matches OpenGL without multisampling.
// `shade` gets the barycentric weights of a, b and c at the pixel center.
template <typename Shade>
void FillTriangle(
  vo::Canvas& canvas, const Vertex& a, const Vertex& b, const Vertex& c, Shade shade)
{
  const float area = (b.X - a.X) * (c.Y - a.Y) - (b.Y - a.Y) * (c.X - a.X);
  if (!(std::abs(area) > 0.f))
  {
    return;
  }
  // Walk the corners counterclockwise (y up); the interior is left of every
  // edge. Edge i is opposite corner i.
  const bool flip = area < 0.f;
  const std::array<const Vertex*, 3> v{ &a, flip ? &c : &b, flip ? &b : &c };
  std::array<bool, 3> bottomLeft;
  for (int i = 0; i < 3; ++i)
  {
    const Vertex& p = *v[(i + 1) % 3];
    const Vertex& q = *v[(i + 2) % 3];
    // Counterclockwise, a bottom edge runs right and a left edge runs down.
    bottomLeft[i] = (q.Y == p.Y && q.X > p.X) || q.Y < p.Y;
  }
  const float invArea = 1.f / std::abs(area);

  const vo::PixelRect r = vo::PixelBounds(std::min({ a.X, b.X, c.X }), std::min({ a.Y, b.Y, c.Y }),
    std::max({ a.X, b.X, c.X }), std::max({ a.Y, b.Y, c.Y }));
  for (int y = r.Y0; y < r.Y1; ++y)
  {
    for (int x = r.X0; x < r.X1; ++x)
    {
      const float px = x + 0.5f;
      const float py = y + 0.5f;
      std::array<float, 3> w;
      bool inside = true;
      for (int i = 0; i < 3 && inside; ++i)
      {
        const Vertex& p = *v[(i + 1) % 3];
        const Vertex& q = *v[(i + 2) % 3];
        w[i] = (q.X - p.X) * (py - p.Y) - (q.Y - p.Y) * (px - p.X);
        inside = w[i] > 0.f || (w[i] == 0.f && bottomLeft[i]);
      }
      if (inside)
      {
        if (flip)
        {
          std::swap(w[1], w[2]);
        }
        canvas.Blend(x, y, shade(w[0] * invArea, w[1] * invArea, w[2] * invArea), 1.f);
      }
    }
  }
}

// The window pixel position of every input point: points are viewport pixels
// relative to the actor's position, or go through TransformCoordinate first.
std::vector<Vertex> WindowVertices(vtkPoints* points, vtkCoordinate* transform, bool useDouble,
  vtkViewport* viewport, vtkActor2D* actor, const vo::Canvas& canvas)
{
  const double* vp = viewport->GetViewport();
  const int* actorPos = actor->GetPositionCoordinate()->GetComputedViewportValue(viewport);
  const double originX = actorPos[0] + vp[0] * canvas.GetFullWidth();
  const double originY = actorPos[1] + vp[1] * canvas.GetFullHeight();

  std::vector<Vertex> verts(points->GetNumberOfPoints());
  for (vtkIdType i = 0; i < points->GetNumberOfPoints(); ++i)
  {
    double p[3];
    points->GetPoint(i, p);
    if (transform)
    {
      transform->SetValue(p);
      if (useDouble)
      {
        const double* d = transform->GetComputedDoubleViewportValue(viewport);
        p[0] = d[0];
        p[1] = d[1];
      }
      else
      {
        const int* d = transform->GetComputedViewportValue(viewport);
        p[0] = d[0];
        p[1] = d[1];
      }
    }
    verts[i] = { static_cast<float>(p[0] + originX), static_cast<float>(p[1] + originY) };
  }
  return verts;
}

// Calls `visit(cellId, npts, ids)` for every cell of `cells`, numbering cells
// from `cellId` on, and returns the next cell id.
template <typename Visit>
vtkIdType ForEachCell(vtkCellArray* cells, vtkIdType cellId, Visit visit)
{
  auto it = vtk::TakeSmartPointer(cells->NewIterator());
  for (it->GoToFirstCell(); !it->IsDoneWithTraversal(); it->GoToNextCell(), ++cellId)
  {
    vtkIdType n;
    const vtkIdType* ids;
    it->GetCurrentCell(n, ids);
    visit(cellId, n, ids);
  }
  return cellId;
}

// Whether mapped colors are per cell rather than per point. Same decision as
// vtkOpenGLPolyDataMapper2D: cell and field data modes color cells, point
// field data colors points, and the default and point data modes color
// points unless the input has no point scalars.
bool UseCellColors(int scalarMode, vtkPolyData* input)
{
  switch (scalarMode)
  {
    case VTK_SCALAR_MODE_USE_CELL_DATA:
    case VTK_SCALAR_MODE_USE_CELL_FIELD_DATA:
    case VTK_SCALAR_MODE_USE_FIELD_DATA:
      return true;
    case VTK_SCALAR_MODE_USE_POINT_FIELD_DATA:
      return false;
    default:
      return input->GetPointData()->GetScalars() == nullptr;
  }
}
} // namespace

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkAnariPolyDataMapper2D);

//------------------------------------------------------------------------------
void vtkAnariPolyDataMapper2D::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkAnariPolyDataMapper2D::CreateOverrideAttributes()
{
  // Selected exactly when the window is.
  return vtkAnariRenderWindow::CreateOverrideAttributes();
}

//------------------------------------------------------------------------------
void vtkAnariPolyDataMapper2D::RenderOverlay(vtkViewport* viewport, vtkActor2D* actor)
{
  auto* window = vtkAnariRenderWindow::SafeDownCast(viewport->GetVTKWindow());
  vtkAnariOverlayAdapter* overlays = window ? window->GetOverlayAdapter() : nullptr;
  vo::Canvas* canvas = overlays ? overlays->GetActiveCanvas() : nullptr;
  vtkPolyData* input = this->GetInput();
  vtkProperty2D* property = actor->GetProperty();
  // Background-located props would go behind the 3D scene, which is already
  // drawn; leave them out rather than draw them in front.
  if (!canvas || !input || property->GetDisplayLocation() == VTK_BACKGROUND_LOCATION)
  {
    return;
  }
  this->GetInputAlgorithm()->Update();
  vtkPoints* points = input->GetPoints();
  if (!points || points->GetNumberOfPoints() == 0)
  {
    return;
  }
  if (!this->LookupTable)
  {
    this->CreateDefaultLookupTable();
  }

  // Clip to the viewport, as OpenGL's viewport does.
  const double* vp = viewport->GetViewport();
  const int fullW = canvas->GetFullWidth();
  const int fullH = canvas->GetFullHeight();
  canvas->SetClip(
    { static_cast<int>(std::lround(vp[0] * fullW)), static_cast<int>(std::lround(vp[1] * fullH)),
      static_cast<int>(std::lround(vp[2] * fullW)), static_cast<int>(std::lround(vp[3] * fullH)) });

  const std::vector<Vertex> verts = WindowVertices(points, this->TransformCoordinate,
    this->TransformCoordinateUseDouble, viewport, actor, *canvas);

  // Colors: mapped scalars per point or per cell, as vtkOpenGLPolyDataMapper2D
  // decides, else the property's color and opacity. MapScalars always returns
  // RGBA: vtkScalarsToColors::MapScalars defaults to VTK_RGBA, and its
  // direct-scalars path converts any component count through ConvertToRGBA.
  vtkUnsignedCharArray* colors = this->MapScalars(property->GetOpacity());
  const bool cellColors = colors && UseCellColors(this->ScalarMode, input);
  const double* rgb = property->GetColor();
  const vo::RGBAColor propertyColor{ static_cast<float>(rgb[0]), static_cast<float>(rgb[1]),
    static_cast<float>(rgb[2]), static_cast<float>(property->GetOpacity()) };
  auto colorAt = [colors, &propertyColor](vtkIdType id) -> vo::RGBAColor
  {
    if (!colors)
    {
      return propertyColor;
    }
    const unsigned char* c = colors->GetPointer(4 * id);
    return { c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, c[3] / 255.f };
  };
  auto pointOrCellColor = [&colorAt, cellColors](vtkIdType cellId, vtkIdType pointId)
  { return colorAt(cellColors ? cellId : pointId); };

  // The bound texture, if any, textures the polygons.
  const TextureSampler sampler(overlays->GetBoundTexture());
  vtkDataArray* tcoords = input->GetPointData()->GetTCoords();
  const bool useTexture = sampler.IsValid() && tcoords && tcoords->GetNumberOfComponents() >= 2;

  auto triangle = [canvas, &verts, cellColors, &colorAt, useTexture, tcoords, &sampler](
                    vtkIdType cellId, vtkIdType ia, vtkIdType ib, vtkIdType ic)
  {
    FillTriangle(*canvas, verts[ia], verts[ib], verts[ic],
      [&colorAt, cellColors, cellId, ia, ib, ic, useTexture, tcoords, &sampler](
        float w0, float w1, float w2)
      {
        vo::RGBAColor c =
          cellColors ? colorAt(cellId) : Mix(colorAt(ia), colorAt(ib), colorAt(ic), w0, w1, w2);
        if (useTexture)
        {
          auto interp = [tcoords, ia, ib, ic, w0, w1, w2](int comp)
          {
            return static_cast<float>(tcoords->GetComponent(ia, comp) * w0 +
              tcoords->GetComponent(ib, comp) * w1 + tcoords->GetComponent(ic, comp) * w2);
          };
          c = Modulate(c, sampler.Sample(interp(0), interp(1)));
        }
        return c;
      });
  };

  // Cells are numbered across verts, lines, polys and strips, in that order.
  const float pointSize = std::max(1.f, property->GetPointSize());
  vtkIdType cellId = ForEachCell(input->GetVerts(), 0,
    [canvas, &verts, pointSize, &pointOrCellColor](
      vtkIdType cell, vtkIdType n, const vtkIdType* ids)
    {
      const float h = 0.5f * pointSize;
      for (vtkIdType i = 0; i < n; ++i)
      {
        // A square `pointSize` wide, like OpenGL's non-antialiased points.
        const Vertex& p = verts[ids[i]];
        const vo::RGBAColor c = pointOrCellColor(cell, ids[i]);
        auto flat = [c](float, float, float) { return c; };
        const Vertex corners[4] = { { p.X - h, p.Y - h }, { p.X + h, p.Y - h },
          { p.X + h, p.Y + h }, { p.X - h, p.Y + h } };
        FillTriangle(*canvas, corners[0], corners[1], corners[2], flat);
        FillTriangle(*canvas, corners[0], corners[2], corners[3], flat);
      }
    });

  // Lines are quads `lineWidth` wide, without caps, like OpenGL's
  // non-antialiased wide lines. A line whose edges fall on pixel centers (an
  // odd width along integer coordinates, the common case) fills the pixels
  // below and left of it, as OpenGL does: nudge it that way off the tie.
  const float halfWidth = 0.5f * std::max(1.f, property->GetLineWidth());
  cellId = ForEachCell(input->GetLines(), cellId,
    [canvas, &verts, halfWidth, &pointOrCellColor](
      vtkIdType cell, vtkIdType n, const vtkIdType* ids)
    {
      constexpr float nudge = 1.f / 256.f;
      for (vtkIdType i = 0; i + 1 < n; ++i)
      {
        const Vertex p{ verts[ids[i]].X - nudge, verts[ids[i]].Y - nudge };
        const Vertex q{ verts[ids[i + 1]].X - nudge, verts[ids[i + 1]].Y - nudge };
        const float len = std::hypot(q.X - p.X, q.Y - p.Y);
        if (len == 0.f)
        {
          continue;
        }
        const float nx = -(q.Y - p.Y) / len * halfWidth;
        const float ny = (q.X - p.X) / len * halfWidth;
        const Vertex corners[4] = { { p.X + nx, p.Y + ny }, { p.X - nx, p.Y - ny },
          { q.X - nx, q.Y - ny }, { q.X + nx, q.Y + ny } };
        const vo::RGBAColor cp = pointOrCellColor(cell, ids[i]);
        const vo::RGBAColor cq = pointOrCellColor(cell, ids[i + 1]);
        // Point colors blend along the segment: corners 0-1 are at p, 2-3 at q.
        FillTriangle(*canvas, corners[0], corners[1], corners[2],
          [cp, cq](float w0, float w1, float)
          { return Mix(cp, cq, {}, w0 + w1, 1.f - w0 - w1, 0.f); });
        FillTriangle(*canvas, corners[0], corners[2], corners[3],
          [cp, cq](float w0, float, float) { return Mix(cp, cq, {}, w0, 1.f - w0, 0.f); });
      }
    });

  cellId = ForEachCell(input->GetPolys(), cellId,
    [&triangle](vtkIdType cell, vtkIdType n, const vtkIdType* ids)
    {
      for (vtkIdType i = 1; i + 1 < n; ++i) // a fan, like OpenGL's convex polygons
      {
        triangle(cell, ids[0], ids[i], ids[i + 1]);
      }
    });

  ForEachCell(input->GetStrips(), cellId,
    [&triangle](vtkIdType cell, vtkIdType n, const vtkIdType* ids)
    {
      for (vtkIdType i = 0; i + 2 < n; ++i)
      {
        triangle(cell, ids[i], ids[i + 1], ids[i + 2]);
      }
    });
}

VTK_ABI_NAMESPACE_END
