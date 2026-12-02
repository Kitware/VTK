// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariOverlayCanvas.h"

#include <algorithm>
#include <cmath>

namespace vtkAnariOverlays
{
VTK_ABI_NAMESPACE_BEGIN

//------------------------------------------------------------------------------
Canvas::Canvas(const ImageView& image)
  : Image(image)
{
  this->FullWidth = image.Tile.FullWidth > 0 ? image.Tile.FullWidth : image.Width;
  this->FullHeight = image.Tile.FullHeight > 0 ? image.Tile.FullHeight : image.Height;
  this->Bounds = { image.Tile.OffsetX, image.Tile.OffsetY, image.Tile.OffsetX + image.Width,
    image.Tile.OffsetY + image.Height };
  this->Clip = this->Bounds;
}

//------------------------------------------------------------------------------
void Canvas::Blend(int x, int y, const RGBAColor& c, float coverage)
{
  if (x < this->Clip.X0 || x >= this->Clip.X1 || y < this->Clip.Y0 || y >= this->Clip.Y1)
  {
    return;
  }
  const float sa = std::min(c.A * coverage, 1.f);
  if (!(sa > 0.f))
  {
    return;
  }
  // OpenGL's blend for VTK overlays: color blends with the destination color
  // whatever its alpha (the ANARI frame's background has alpha 0 but shows in
  // RGB readback), alpha accumulates with source-over.
  std::uint8_t* p = this->Pixel(x, y);
  const float out[4] = { c.R * sa + p[0] / 255.f * (1.f - sa), c.G * sa + p[1] / 255.f * (1.f - sa),
    c.B * sa + p[2] / 255.f * (1.f - sa), sa + p[3] / 255.f * (1.f - sa) };
  for (int i = 0; i < 4; ++i)
  {
    p[i] = static_cast<std::uint8_t>(std::lround(std::clamp(out[i], 0.f, 1.f) * 255.f));
  }
}

//------------------------------------------------------------------------------
void Canvas::BlitCoverage(
  const std::uint8_t* coverage, int w, int h, int left, int top, const RGBAColor& c)
{
  for (int row = 0; row < h; ++row)
  {
    const int y = top - row;
    if (y < this->Clip.Y0 || y >= this->Clip.Y1)
    {
      continue;
    }
    for (int col = 0; col < w; ++col)
    {
      const std::uint8_t a = coverage[std::size_t(row) * w + col];
      if (a)
      {
        this->Blend(left + col, y, c, a / 255.f);
      }
    }
  }
}

//------------------------------------------------------------------------------
void Canvas::DrawText(const GlyphRun& run, float x, float y, const TextStyle& style)
{
  if (vtkMath::IsNan(x) || vtkMath::IsNan(y))
  {
    return;
  }
  const float opacity = std::clamp(style.Opacity, 0.f, 1.f);
  const int left = ToPixel(std::round(x));
  const int top = ToPixel(std::round(y)) + run.Height - 1;
  if (style.Shadow)
  {
    RGBAColor shadow = style.ShadowColor;
    shadow.A *= opacity;
    this->BlitCoverage(run.Coverage.data(), run.Width, run.Height, left + style.ShadowOffset[0],
      top + style.ShadowOffset[1], shadow);
  }
  RGBAColor c = style.Color;
  c.A *= opacity;
  this->BlitCoverage(run.Coverage.data(), run.Width, run.Height, left, top, c);
}

//------------------------------------------------------------------------------
GlyphRun TextRenderer::Layout(std::string_view text, const TextStyle& style) const
{
  return this->LayoutAtSize(text, style, style.PixelSize * this->DPIScale);
}

//------------------------------------------------------------------------------
GlyphRun TextRenderer::LayoutAtSize(
  std::string_view text, const TextStyle& style, float pixelSize) const
{
  GlyphRun run = this->Provider ? this->Provider(text, style, pixelSize)
                                : FreeTypeGlyphRun(text, style, pixelSize);
  if (run.Width < 0 || run.Height < 0 ||
    run.Coverage.size() < std::size_t(run.Width) * std::size_t(run.Height))
  {
    return GlyphRun{};
  }
  return run;
}

VTK_ABI_NAMESPACE_END
} // namespace vtkAnariOverlays
