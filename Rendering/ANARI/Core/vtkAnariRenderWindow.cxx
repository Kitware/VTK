// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "vtkAnariRenderWindow.h"

#include "vtkCommand.h"
#include "vtkLogger.h"
#include "vtkObjectFactory.h"
#include "vtkOverrideAttribute.h"
#include "vtkRendererCollection.h"
#include "vtkSmartPointer.h"
#include "vtkUnsignedCharArray.h"

#include "Private/vtkAnariOverlayAdapter.h"
#include "vtkAnariDevice.h"
#include "vtkAnariRenderer.h"
#include "vtkAnariSceneGraph.h"
#include "vtkAnariViewNodeFactory.h"

VTK_ABI_NAMESPACE_BEGIN
//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkAnariRenderWindow);

//------------------------------------------------------------------------------
vtkOverrideAttribute* vtkAnariRenderWindow::CreateOverrideAttributes()
{
  auto* supportRenderPassAttribute =
    vtkOverrideAttribute::CreateAttributeChain("SupportRenderPass", "false", nullptr);
  auto* renderingBackendAttribute = vtkOverrideAttribute::CreateAttributeChain(
    "RenderingBackend", "ANARI", supportRenderPassAttribute);
  return renderingBackendAttribute;
}

//------------------------------------------------------------------------------
void vtkAnariRenderWindow::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "DrawOverlays: " << (this->DrawOverlays ? "On" : "Off") << "\n";

  if (this->AnariSceneGraph)
  {
    this->AnariSceneGraph->PrintSelf(os, indent);
  }
  this->AnariDevice->PrintSelf(os, indent);
  this->AnariRenderer->PrintSelf(os, indent);
  this->AnariFactory->PrintSelf(os, indent);
}

//------------------------------------------------------------------------------
vtkAnariRenderWindow::vtkAnariRenderWindow()
  : OverlayAdapter(new vtkAnariOverlayAdapter)
{
  this->OffScreenRenderingOn();

  this->AnariDevice->SetOnNewDeviceCallback(
    [&]() { this->AnariRenderer->SetAnariDevice(this->AnariDevice); });
}

//------------------------------------------------------------------------------
vtkAnariRenderWindow::~vtkAnariRenderWindow() = default;

//------------------------------------------------------------------------------
vtkAnariSceneGraph* vtkAnariRenderWindow::GetSceneGraph()
{
  return this->AnariSceneGraph;
}

//------------------------------------------------------------------------------
unsigned char* vtkAnariRenderWindow::GetPixelData(
  int x1, int y1, int x2, int y2, int vtkNotUsed(front), int vtkNotUsed(right))
{
  return this->SampleSourceColorBuffer(x1, y1, x2, y2, 3);
}

//------------------------------------------------------------------------------
unsigned char* vtkAnariRenderWindow::GetRGBACharPixelData(
  int x1, int y1, int x2, int y2, int vtkNotUsed(front), int vtkNotUsed(right))
{
  return this->SampleSourceColorBuffer(x1, y1, x2, y2, 4);
}

//------------------------------------------------------------------------------
int vtkAnariRenderWindow::GetPixelData(int x1, int y1, int x2, int y2, int vtkNotUsed(front),
  vtkUnsignedCharArray* data, int vtkNotUsed(right))
{
  return this->SampleSourceColorBuffer(x1, y1, x2, y2, 3, data);
}

//------------------------------------------------------------------------------
int vtkAnariRenderWindow::GetRGBACharPixelData(int x1, int y1, int x2, int y2,
  int vtkNotUsed(front), vtkUnsignedCharArray* data, int vtkNotUsed(right))
{
  return this->SampleSourceColorBuffer(x1, y1, x2, y2, 4, data);
}

//------------------------------------------------------------------------------
void vtkAnariRenderWindow::DoStereoRender()
{
  if (!this->AnariDevice->AnariInitialized())
  {
    if (!this->AnariDevice->SetupAnariDeviceFromLibrary(
          "environment", "default", this->UseDebugDevice))
    {
      vtkLogF(ERROR, "Could not initialize ANARI device.");
      return;
    }
  }

  // Assuming there is one renderer
  vtkRenderer* renderer = this->GetRenderers()->GetFirstRenderer();

  if (!renderer)
  {
    return;
  }

  // Setup scene graph
  if (!this->AnariSceneGraph)
  {
    vtkAnariSceneGraph* sceneGraph =
      vtkAnariSceneGraph::SafeDownCast(this->AnariFactory->CreateNode(renderer));
    this->AnariSceneGraph = vtkSmartPointer<vtkAnariSceneGraph>::Take(sceneGraph);

    this->AnariSceneGraph->SetAnariDevice(this->AnariDevice);
    this->AnariSceneGraph->SetAnariRenderer(this->AnariRenderer);
  }
  else if (this->AnariRenderer != this->AnariSceneGraph->GetAnariRenderer())
  {
    this->AnariSceneGraph->SetAnariRenderer(this->AnariRenderer);
  }

  // Setup frame
  vtkAnariSceneGraph* anariRendererNode =
    vtkAnariSceneGraph::SafeDownCast(this->AnariSceneGraph->GetViewNodeFor(renderer));
  anariRendererNode->SetSize(this->GetSize());
  anariRendererNode->SetViewport(this->GetTileViewport());
  anariRendererNode->SetScale(this->GetTileScale());

  // Internal ANARI render call
  renderer->InvokeEvent(vtkCommand::StartEvent);
  this->AnariSceneGraph->TraverseAllPasses();
  // Overlays go on top of the finished frame, before anyone reads pixels.
  if (this->DrawOverlays)
  {
    const int* frameSize = anariRendererNode->GetSize();
    this->OverlayAdapter->Draw(
      this, anariRendererNode->GetWritableBuffer(), frameSize[0], frameSize[1]);
  }
  renderer->InvokeEvent(vtkCommand::EndEvent);
}

//------------------------------------------------------------------------------
unsigned char* vtkAnariRenderWindow::SampleSourceColorBuffer(
  int x1, int y1, int x2, int y2, int channelCount)
{
  bool success;
  return this->SampleSourceColorBuffer(x1, y1, x2, y2, channelCount, success);
}

//------------------------------------------------------------------------------
unsigned char* vtkAnariRenderWindow::SampleSourceColorBuffer(
  int x1, int y1, int x2, int y2, int channelCount, bool& success)
{
  if (!this->AnariSceneGraph)
  {
    success = false;
    return nullptr;
  }

  // Re-order rectangle
  int xBegin = std::min(x1, x2);
  int xEnd = std::max(x1, x2);
  int yBegin = std::min(y1, y2);
  int yEnd = std::max(y1, y2);

  int width = xEnd - xBegin + 1;
  int height = yEnd - yBegin + 1;

  if (width > this->GetWidth() || height > this->GetHeight())
  {
    success = false;
    return nullptr;
  }

  unsigned char* buffer = new unsigned char[width * height * channelCount];

  for (int y = 0; y < height; y++)
  {
    int sourceYPos = y + yBegin;
    for (int x = 0; x < width; x++)
    {
      int sourceXPos = x + xBegin;
      int destOffset = (y * width + x) * channelCount;
      const unsigned char* sourcePixelData = this->SampleSourceColorBuffer(sourceXPos, sourceYPos);
      if (!sourcePixelData)
      {
        success = false;
        return nullptr;
      }

      for (int channel = 0; channel < channelCount; channel++)
      {
        buffer[destOffset + channel] = sourcePixelData[channel];
      }
    }
  }

  success = true;
  return buffer;
}

//------------------------------------------------------------------------------
int vtkAnariRenderWindow::SampleSourceColorBuffer(
  int x1, int y1, int x2, int y2, int channelCount, vtkUnsignedCharArray* data)
{
  bool success = true;
  unsigned char* pixelBuffer = this->SampleSourceColorBuffer(x1, y1, x2, y2, channelCount, success);
  if (!success)
  {
    return VTK_ERROR;
  }

  const vtkIdType pixelBufferWidth = std::abs(x2 - x1) + 1;
  const vtkIdType pixelBufferHeight = std::abs(y2 - y1) + 1;

  // `SetVoidArray` counts values, not pixels, so the channels have to be
  // accounted for in both the component count and the size.
  data->SetNumberOfComponents(channelCount);
  data->SetVoidArray(static_cast<void*>(pixelBuffer),
    pixelBufferWidth * pixelBufferHeight * channelCount, 0,
    vtkUnsignedCharArray::VTK_DATA_ARRAY_DELETE);

  return VTK_OK;
}

//------------------------------------------------------------------------------
const unsigned char* vtkAnariRenderWindow::SampleSourceColorBuffer(int x, int y) const
{
  const unsigned char* sourcePixelData = this->AnariSceneGraph->GetBuffer();
  if (!sourcePixelData)
  {
    return nullptr;
  }

  int pixelOffset = (y * this->GetWidth() + x) * 4;
  return sourcePixelData + pixelOffset;
}

//------------------------------------------------------------------------------
int vtkAnariRenderWindow::GetWidth() const
{
  return this->AnariSceneGraph->GetSize()[0];
}

//------------------------------------------------------------------------------
int vtkAnariRenderWindow::GetHeight() const
{
  return this->AnariSceneGraph->GetSize()[1];
}

VTK_ABI_NAMESPACE_END
