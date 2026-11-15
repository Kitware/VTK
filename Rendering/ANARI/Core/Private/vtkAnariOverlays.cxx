// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariOverlays.h"

#include "vtkAnariOverlayCanvas.h"
#include "vtkFreeTypeTools.h"
#include "vtkImageData.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkTextProperty.h"

#include <algorithm>
#include <cmath>

namespace vtkAnariOverlays
{
VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
GlyphRun FreeTypeGlyphRun(std::string_view text, const TextStyle& style, float pixelSize)
{
  GlyphRun run;
  if (text.empty() || !(pixelSize > 0.f) || pixelSize > 4096.f)
  {
    return run;
  }

  // White, opaque, unpadded text anchored at its left end and bottom: the
  // image's alpha is the coverage and its origin is the anchor.
  vtkNew<vtkTextProperty> property;
  property->SetFontFamily(style.FontFamily);
  if (style.FontFamily == VTK_FONT_FILE)
  {
    property->SetFontFile(style.FontFile.c_str());
  }
  property->SetFontSize(std::max(1, static_cast<int>(std::lround(pixelSize))));
  property->SetBold(style.Bold);
  property->SetItalic(style.Italic);
  property->SetColor(1.0, 1.0, 1.0);
  property->SetOpacity(1.0);
  property->SetBackgroundOpacity(0.0);
  property->SetFrame(false);
  property->SetShadow(false);
  property->SetOrientation(0.0);
  property->SetJustificationToLeft();
  property->SetVerticalJustificationToBottom();

  // Render unscaled: the caller has already applied the context's DPIScale.
  const vtkStdString str(text.data(), text.size());
  vtkFreeTypeTools* freeType = vtkFreeTypeTools::GetInstance();
  vtkNew<vtkImageData> image;
  if (!freeType->RenderString(property, str, ReferenceDPI, image))
  {
    return run;
  }

  int extent[6];
  image->GetExtent(extent);
  if (image->GetNumberOfScalarComponents() != 4 || extent[1] < extent[0] || extent[3] < extent[2])
  {
    return run;
  }
  auto alpha = [&image](int x, int y)
  { return static_cast<const unsigned char*>(image->GetScalarPointer(x, y, 0))[3]; };

  // Trim to the drawn pixels.
  int x0 = extent[1] + 1;
  int x1 = extent[0] - 1;
  int y0 = extent[3] + 1;
  int y1 = extent[2] - 1;
  for (int y = extent[2]; y <= extent[3]; ++y)
  {
    for (int x = extent[0]; x <= extent[1]; ++x)
    {
      if (alpha(x, y))
      {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y);
      }
    }
  }
  if (x1 < x0 || y1 < y0)
  {
    return run;
  }

  run.Width = x1 - x0 + 1;
  run.Height = y1 - y0 + 1;
  run.Coverage.resize(std::size_t(run.Width) * run.Height);
  for (int row = 0; row < run.Height; ++row)
  {
    for (int col = 0; col < run.Width; ++col)
    {
      run.Coverage[std::size_t(row) * run.Width + col] = alpha(x0 + col, y1 - row);
    }
  }
  return run;
}

VTK_ABI_NAMESPACE_END
} // namespace vtkAnariOverlays
