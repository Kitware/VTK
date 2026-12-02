// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariOverlayAdapter.h"

#include "vtkAnariOverlayCanvas.h"
#include "vtkAnariOverlays.h"
#include "vtkLogger.h"
#include "vtkPolyDataMapper2D.h"
#include "vtkProp.h"
#include "vtkProp3D.h"
#include "vtkPropCollection.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkTexture.h"

#include <algorithm>
#include <cmath>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
namespace vo = vtkAnariOverlays;

// Whether the object factory hands out the CPU 2D mapper and texture. Props
// create their mappers through the factory when they are constructed, and the
// overrides carry vtkAnariRenderWindow's attributes, so this holds whenever
// the factory picks the ANARI window. Checked because an OpenGL mapper must
// never render here: there is no OpenGL context.
bool FactoryProvidesAnari2D()
{
  auto mapper = vtkSmartPointer<vtkPolyDataMapper2D>::Take(vtkPolyDataMapper2D::New());
  auto texture = vtkSmartPointer<vtkTexture>::Take(vtkTexture::New());
  return mapper->IsA("vtkAnariPolyDataMapper2D") && texture->IsA("vtkAnariTexture");
}
} // namespace

//------------------------------------------------------------------------------
vtkAnariOverlayAdapter::vtkAnariOverlayAdapter()
  : Anari2D(FactoryProvidesAnari2D())
{
}

//------------------------------------------------------------------------------
void vtkAnariOverlayAdapter::Draw(
  vtkRenderWindow* window, unsigned char* rgba, int width, int height)
{
  vtkRendererCollection* renderers = window->GetRenderers();
  vtkRenderer* mainRenderer = renderers ? renderers->GetFirstRenderer() : nullptr;
  if (!mainRenderer || !rgba || width <= 0 || height <= 0)
  {
    return;
  }

  // The frame is the window's current tile; lay out against the whole window.
  const double* tile = window->GetTileViewport();
  const double tileW = tile[2] - tile[0];
  const double tileH = tile[3] - tile[1];
  vo::DrawContext context;
  context.Image.Data = rgba;
  context.Image.Width = width;
  context.Image.Height = height;
  if (tileW > 0.0 && tileH > 0.0 && (tileW < 1.0 || tileH < 1.0))
  {
    const int fullW = static_cast<int>(std::lround(width / tileW));
    const int fullH = static_cast<int>(std::lround(height / tileH));
    context.Image.Tile = { fullW, fullH, static_cast<int>(std::lround(tile[0] * fullW)),
      static_cast<int>(std::lround(tile[1] * fullH)) };
  }
  const int* tileScale = window->GetTileScale();
  context.DPIScale = static_cast<float>(static_cast<double>(window->GetDPI()) / vo::ReferenceDPI *
    std::max(tileScale[0], tileScale[1]));

  vo::Canvas canvas(context.Image);
  this->ActiveCanvas = &canvas;
  // Back to front by layer, as vtkRendererCollection::Render does. The main
  // renderer is drawn even with Draw off, because the window renders its 3D
  // scene regardless.
  for (int layer = 0; layer < window->GetNumberOfLayers(); ++layer)
  {
    vtkCollectionSimpleIterator rit;
    renderers->InitTraversal(rit);
    while (vtkRenderer* renderer = renderers->GetNextRenderer(rit))
    {
      if (renderer->GetLayer() == layer && (renderer == mainRenderer || renderer->GetDraw()))
      {
        this->DrawRenderer(renderer, renderer == mainRenderer);
      }
    }
  }
  this->ActiveCanvas = nullptr;
  this->BoundTexture = nullptr;
}

//------------------------------------------------------------------------------
void vtkAnariOverlayAdapter::DrawRenderer(vtkRenderer* renderer, bool isMain)
{
  std::vector<vtkProp*> props2D;
  vtkPropCollection* props = renderer->GetViewProps();
  vtkCollectionSimpleIterator it;
  props->InitTraversal(it);
  while (vtkProp* prop = props->GetNextProp(it))
  {
    if (!prop->GetVisibility())
    {
      continue;
    }
    const bool is3D = vtkProp3D::SafeDownCast(prop) != nullptr;
    if (isMain && is3D)
    {
      continue; // rendered by ANARI
    }
    if (!is3D && this->Anari2D)
    {
      props2D.push_back(prop);
    }
    else
    {
      const std::string what = prop->GetClassName();
      this->ReportSkipped(is3D ? what + " outside the window's first vtkRenderer"
                               : what +
            " (the object factory did not provide "
            "vtkAnariPolyDataMapper2D)");
    }
  }

  // As vtkRenderer does: 2D props lay themselves out in RenderOpaqueGeometry
  // and draw in RenderOverlay, through vtkAnariPolyDataMapper2D.
  for (vtkProp* prop : props2D)
  {
    prop->RenderOpaqueGeometry(renderer);
  }
  for (vtkProp* prop : props2D)
  {
    prop->RenderOverlay(renderer);
  }
}

//------------------------------------------------------------------------------
void vtkAnariOverlayAdapter::ReportSkipped(const std::string& what)
{
  if (this->ReportedSkips.insert(what).second)
  {
    vtkLogF(TRACE, "vtkAnariRenderWindow: %s not drawn.", what.c_str());
  }
}

VTK_ABI_NAMESPACE_END
