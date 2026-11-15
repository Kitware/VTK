// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @file   vtkAnariOverlays.h
 * @brief  CPU overlay drawing types for the pure-ANARI render window.
 *
 * Plain structs, with no VTK object dependency, describing what is drawn into
 * a caller-owned CPU RGBA8 image on top of a finished frame. Text is
 * rasterized with vtkFreeTypeTools unless the context supplies another glyph
 * provider.
 *
 * Conventions:
 * - Row 0 of an image is the bottom row.
 * - Colors are display values (e.g. vtkProperty colors) blended straight
 *   into the 8-bit image with no gamma conversion, as VTK's OpenGL path draws
 *   them. Alpha is straight (non-premultiplied).
 * - Blending matches OpenGL's for VTK overlays: color is source-over the
 *   destination color whatever the destination alpha, and alpha accumulates.
 * - Drawing never touches pixels outside the canvas's clip rectangle.
 *
 * Private to VTK::RenderingAnariCore; not installed.
 */

#ifndef vtkAnariOverlays_h
#define vtkAnariOverlays_h

#include "vtkRenderingAnariCoreModule.h" // For export macro
#include "vtkSystemIncludes.h"           // For VTK_ARIAL

#include <array>       // For std::array
#include <cstdint>     // For std::uint8_t
#include <functional>  // For std::function
#include <optional>    // For std::optional
#include <string>      // For std::string
#include <string_view> // For std::string_view
#include <vector>      // For std::vector

namespace vtkAnariOverlays
{
VTK_ABI_NAMESPACE_BEGIN

/**
 * The DPI at which overlays are drawn unscaled. It is 72, the number of
 * typographic points per inch, so a font size in points is a size in pixels;
 * it is also vtkWindow's default DPI. A window's DPI / ReferenceDPI is how much
 * its overlays are scaled up.
 */
constexpr int ReferenceDPI = 72;

/**
 * Where an image sits inside the full logical viewport. Used for tiled
 * rendering: overlays lay out against the full viewport and are clipped to the
 * tile. Leave FullWidth/FullHeight at 0 when the image is the whole viewport.
 */
struct TileMapping
{
  int FullWidth = 0;
  int FullHeight = 0;
  int OffsetX = 0; // tile origin within the full viewport, in pixels
  int OffsetY = 0;
};

/**
 * A tightly packed RGBA8 image.
 */
struct ImageView
{
  std::uint8_t* Data = nullptr;
  int Width = 0;
  int Height = 0;
  TileMapping Tile;
};

struct RGBAColor
{
  float R = 0.f;
  float G = 0.f;
  float B = 0.f;
  float A = 1.f;
};

struct TextStyle
{
  RGBAColor Color{ 1.f, 1.f, 1.f, 1.f };
  float Opacity = 1.f;
  float PixelSize = 14.f; // before the context's DPIScale is applied
  bool Bold = false;
  bool Italic = false;
  int FontFamily = VTK_ARIAL; // VTK_ARIAL, VTK_COURIER, VTK_TIMES or VTK_FONT_FILE
  std::string FontFile;       // used with VTK_FONT_FILE
  bool Shadow = false;
  RGBAColor ShadowColor{ 0.f, 0.f, 0.f, 1.f };
  std::array<int, 2> ShadowOffset{ 1, -1 }; // pixels, y up
};

/**
 * An 8-bit coverage bitmap for a run of text, trimmed to its drawn pixels,
 * row 0 at the TOP. It has one byte per pixel, the glyphs' alpha, and no
 * color: the text and its shadow are the same mask drawn in two colors.
 */
struct GlyphRun
{
  int Width = 0;
  int Height = 0;
  std::vector<std::uint8_t> Coverage; // Width * Height, row 0 at the top
};

/**
 * Rasterizes text into a coverage bitmap. `pixelSize` already includes the
 * context's DPIScale; the style's color, opacity and shadow are applied by
 * the caller, not the provider.
 */
using GlyphProvider =
  std::function<GlyphRun(std::string_view text, const TextStyle& style, float pixelSize)>;

struct DrawContext
{
  ImageView Image;
  // Rasterizes text; empty uses FreeTypeGlyphRun. Tests substitute a provider
  // with known glyph boxes so layout checks don't depend on the font.
  GlyphProvider Glyphs;
  float DPIScale = 1.f; // multiplies text sizes, line widths and margins
};

//------------------------------------------------------------------------------
// Text

/**
 * The default glyph provider: rasterizes `text` with vtkFreeTypeTools, using
 * the style's font family, font file, bold and italic flags. The bitmap is
 * trimmed to the drawn pixels.
 */
GlyphRun FreeTypeGlyphRun(std::string_view text, const TextStyle& style, float pixelSize);

VTK_ABI_NAMESPACE_END
} // namespace vtkAnariOverlays

#endif
// VTK-HeaderTest-Exclude: vtkAnariOverlays.h
