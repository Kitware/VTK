// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @file   vtkAnariOverlayCanvas.h
 * @brief  Rasterizer and text layout for drawing overlays into a CPU image.
 *
 * Everything is expressed in logical-viewport pixel coordinates (y up, origin
 * at the bottom-left of the full viewport); the canvas maps them into the
 * caller's image (a tile of that viewport) and clips to both the image and the
 * current clip rectangle.
 *
 * Private to VTK::RenderingAnariCore; not installed.
 */

#ifndef vtkAnariOverlayCanvas_h
#define vtkAnariOverlayCanvas_h

#include "vtkAnariOverlays.h" // For ImageView, RGBAColor, GlyphRun, DrawContext
#include "vtkMath.h"          // For vtkMath::IsNan

#include <algorithm>   // For std::clamp, std::max, std::min
#include <cmath>       // For std::ceil, std::floor
#include <cstddef>     // For std::size_t
#include <cstdint>     // For std::uint8_t
#include <string_view> // For std::string_view

namespace vtkAnariOverlays
{
VTK_ABI_NAMESPACE_BEGIN

/**
 * An axis-aligned pixel rectangle covering [X0, X1) x [Y0, Y1). It is empty
 * when X1 <= X0 or Y1 <= Y0.
 */
struct PixelRect
{
  int X0 = 0;
  int Y0 = 0;
  int X1 = 0;
  int Y1 = 0;

  /**
   * Returns the overlap of this rectangle and `o`. The result is empty (and may
   * have X1 < X0 or Y1 < Y0) when they don't overlap.
   */
  PixelRect Intersect(const PixelRect& o) const
  {
    return { std::max(this->X0, o.X0), std::max(this->Y0, o.Y0), std::min(this->X1, o.X1),
      std::min(this->Y1, o.Y1) };
  }
};

// Converts an integral-valued pixel coordinate to int, clamped far inside
// int range so huge coordinates can't overflow. NaN maps to 0.
inline int ToPixel(float v)
{
  constexpr double limit = double(1 << 24);
  return vtkMath::IsNan(v) ? 0 : static_cast<int>(std::clamp(double(v), -limit, limit));
}

// Smallest pixel rectangle covering the float rectangle [x0, x1] x [y0, y1];
// any NaN gives an empty rectangle.
inline PixelRect PixelBounds(float x0, float y0, float x1, float y1)
{
  if (vtkMath::IsNan(x0) || vtkMath::IsNan(y0) || vtkMath::IsNan(x1) || vtkMath::IsNan(y1))
  {
    return {};
  }
  return { ToPixel(std::floor(x0)), ToPixel(std::floor(y0)), ToPixel(std::ceil(x1)),
    ToPixel(std::ceil(y1)) };
}

/**
 * Draws overlay primitives into a caller-owned RGBA8 image.
 *
 * A Canvas wraps an ImageView without owning its pixels and is only valid
 * while that image is. It is responsible for:
 * - mapping logical-viewport pixel coordinates (y up, origin at the
 *   bottom-left of the full viewport) to pixels of the image, which may be
 *   one tile of that viewport;
 * - clipping every write to the image and to the clip set with SetClip;
 * - blending: source-over with straight alpha, as described in
 *   vtkAnariOverlays.h;
 * - the primitives built on that: coverage bitmaps and text glyph runs.
 *
 * vtkAnariOverlayAdapter creates one per frame for vtkAnariPolyDataMapper2D
 * to draw into.
 */
class Canvas
{
public:
  explicit Canvas(const ImageView& image);

  bool IsValid() const
  {
    return this->Image.Data && this->Image.Width > 0 && this->Image.Height > 0;
  }
  int GetFullWidth() const { return this->FullWidth; }
  int GetFullHeight() const { return this->FullHeight; }

  // Restrict drawing to `r` (logical pixels) intersected with the image.
  void SetClip(const PixelRect& r) { this->Clip = this->Bounds.Intersect(r); }

  // Source-over blend of `c` (straight alpha) scaled by `coverage` into the
  // logical pixel (x, y). Pixels outside the clip are ignored.
  void Blend(int x, int y, const RGBAColor& c, float coverage);

  // Draws a single-color mask: `coverage` holds one byte per pixel (w * h,
  // row 0 at the top), the alpha of `c` drawn there, and is not an RGBA
  // image. Each byte scales c.A before blending. Its top-left pixel lands on
  // logical pixel (left, top).
  void BlitCoverage(
    const std::uint8_t* coverage, int w, int h, int left, int top, const RGBAColor& c);

  // Draws `run`'s coverage bitmap with its bottom-left corner at (x, y),
  // rounded to whole logical pixels, shadow first when the style has one.
  void DrawText(const GlyphRun& run, float x, float y, const TextStyle& style);

private:
  std::uint8_t* Pixel(int x, int y) const
  {
    const int ix = x - this->Image.Tile.OffsetX;
    const int iy = y - this->Image.Tile.OffsetY;
    return this->Image.Data + (std::size_t(iy) * std::size_t(this->Image.Width) + ix) * 4;
  }

  ImageView Image;
  int FullWidth = 0;
  int FullHeight = 0;
  PixelRect Bounds;
  PixelRect Clip;
};

class TextRenderer
{
public:
  explicit TextRenderer(const DrawContext& context)
    : Provider(context.Glyphs)
    , DPIScale(context.DPIScale > 0.f ? context.DPIScale : 1.f)
  {
  }

  // Lays out `text` at the style's PixelSize times the DPI scale.
  GlyphRun Layout(std::string_view text, const TextStyle& style) const;
  // Lays out `text` at `pixelSize` image pixels, ignoring the style's size.
  GlyphRun LayoutAtSize(std::string_view text, const TextStyle& style, float pixelSize) const;

  float GetDPIScale() const { return this->DPIScale; }

private:
  GlyphProvider Provider;
  float DPIScale;
};

VTK_ABI_NAMESPACE_END
} // namespace vtkAnariOverlays

#endif
// VTK-HeaderTest-Exclude: vtkAnariOverlayCanvas.h
