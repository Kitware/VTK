// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#ifdef _WIN32
#define _USE_MATH_DEFINES
#endif

#include <anari/anari_cpp/ext/std.h>

#include "vtkAnariSceneGraph.h"

#include "vtkAnariActorNode.h"
#include "vtkAnariCameraNode.h"
#include "vtkAnariDevice.h"
#include "vtkAnariLightNode.h"
#include "vtkAnariProfiling.h"
#include "vtkAnariRenderer.h"
#include "vtkAnariVolumeNode.h"

#include "vtkAbstractVolumeMapper.h"
#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkDataArray.h"
#include "vtkDataObject.h"
#include "vtkHardwareSelector.h"
#include "vtkIdTypeArray.h"
#include "vtkInformation.h"
#include "vtkInformationIntegerKey.h"
#include "vtkInformationKey.h"
#include "vtkInformationObjectBaseKey.h"
#include "vtkInformationStringKey.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkMapper.h"
#include "vtkObjectFactory.h"
#include "vtkProp.h"
#include "vtkRenderMaterialLibrary.h"
#include "vtkRenderWindow.h"
#include "vtkRenderer.h"
#include "vtkStringFormatter.h"
#include "vtkTexture.h"
#include "vtkWeakPointer.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

using namespace anari::std_types;

vtkInformationKeyMacro(vtkAnariSceneGraph, COMPOSITE_ON_GL, Integer);
vtkInformationKeyMacro(vtkAnariSceneGraph, ACCUMULATION_COUNT, Integer);
vtkInformationKeyMacro(vtkAnariSceneGraph, MATERIAL_LIBRARY, ObjectBase);
vtkInformationKeyMacro(vtkAnariSceneGraph, MATERIAL_NAMES, String);

struct RendererChangeCallback : vtkCommand
{
  vtkTypeMacro(RendererChangeCallback, vtkCommand);

  static RendererChangeCallback* New() { return new RendererChangeCallback; }

  void Execute(vtkObject* vtkNotUsed(caller), unsigned long vtkNotUsed(eventId),
    void* vtkNotUsed(callData)) override
  {
    this->AnariRendererModifiedTime->Modified();
  }

  vtkTimeStamp* AnariRendererModifiedTime{ nullptr };
};

class vtkAnariSceneGraphInternals
{
public:
  vtkAnariSceneGraphInternals(vtkAnariSceneGraph*);
  ~vtkAnariSceneGraphInternals();

  struct SelectionTarget
  {
    vtkWeakPointer<vtkProp> Prop;
    vtkAnariSceneGraph::SelectionInfo Info;
    bool HasCells{ true };
  };

  uint32_t AddSelectionTarget(const vtkAnariSceneGraph::SelectionInfo& info, bool hasCells)
  {
    this->SelectionTargets.push_back({ info.Prop, info, hasCells });
    return static_cast<uint32_t>(this->SelectionTargets.size());
  }

  vtkAnariSceneGraph* Owner{ nullptr };

  std::vector<uint8_t> ColorBuffer;
  std::vector<float> DepthBuffer;
  std::vector<uint32_t> ObjectIdBuffer;
  std::vector<uint32_t> PrimitiveIdBuffer;
  std::vector<uint8_t> SelectionBuffer;
  std::vector<SelectionTarget> SelectionTargets;
  bool IdChannelsRequested{ false };

  int ImageX;
  int ImageY;

  bool CompositeOnGL{ false };
  bool OnlyUpdateWorld{ false };

  vtkSmartPointer<vtkAnariDevice> AnariDevice{ nullptr };
  vtkSmartPointer<vtkAnariRenderer> AnariRenderer{ nullptr };
  anari::Renderer PublishedRenderer{ nullptr };

  anari::World AnariWorld{ nullptr };
  anari::Frame AnariFrame{ nullptr };

  std::vector<anari::Surface> AnariSurfaces;
  std::vector<anari::Volume> AnariVolumes;
  std::vector<anari::Light> AnariLights;

  // The renderer outlives this scene graph and the callback points back into
  // it, so the observer has to come off again.
  vtkWeakPointer<vtkRenderer> ObservedRenderer;
  unsigned long RendererObserverTag{ 0 };

  int MaxPropId = 0;
};

vtkAnariSceneGraphInternals::vtkAnariSceneGraphInternals(vtkAnariSceneGraph* owner)
  : Owner(owner)
{
}

vtkAnariSceneGraphInternals::~vtkAnariSceneGraphInternals()
{
  if (this->RendererObserverTag != 0 && this->ObservedRenderer)
  {
    this->ObservedRenderer->RemoveObserver(this->RendererObserverTag);
    this->RendererObserverTag = 0;
  }

  if (this->AnariDevice)
  {
    anari::Device d = this->AnariDevice->GetHandle();
    if (d)
    {
      anari::release(d, this->AnariWorld);
      anari::release(d, this->AnariFrame);
    }
  }
}

//============================================================================

vtkStandardNewMacro(vtkAnariSceneGraph);

//----------------------------------------------------------------------------
vtkAnariSceneGraph::vtkAnariSceneGraph()
{
  this->Internal = new vtkAnariSceneGraphInternals(this);
  InvalidateSceneStructure();
}

//----------------------------------------------------------------------------
vtkAnariSceneGraph::~vtkAnariSceneGraph()
{
  delete this->Internal;
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::InitAnariFrame(vtkRenderer* ren)
{
  if (this->Internal->AnariFrame != nullptr)
  {
    return;
  }

  auto anariDevice = this->GetDevice()->GetHandle();
  this->Internal->AnariFrame = anari::newObject<anari::Frame>(anariDevice);
  anari::setParameter(anariDevice, this->Internal->AnariFrame, "channel.color", ANARI_UFIXED8_VEC4);
  anari::setParameter(anariDevice, this->Internal->AnariFrame, "channel.depth", ANARI_FLOAT32);
  anari::commitParameters(anariDevice, this->Internal->AnariFrame);

  if (this->Internal->RendererObserverTag == 0)
  {
    // Keyed on our own tag: HasObserver() would report anyone's observer.
    vtkNew<RendererChangeCallback> cc;
    cc->AnariRendererModifiedTime = &this->AnariRendererModifiedTime;
    this->Internal->ObservedRenderer = ren;
    this->Internal->RendererObserverTag = ren->AddObserver(vtkCommand::ModifiedEvent, cc);
    cc->Execute(nullptr, vtkCommand::ModifiedEvent, nullptr);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::SetupAnariRendererParameters(vtkRenderer* ren)
{
  if (this->Internal->AnariRenderer &&
    this->Internal->AnariRenderer->GetHandle() != this->Internal->PublishedRenderer)
  {
    this->SetAnariRenderer(this->Internal->AnariRenderer);
  }

  if (this->AnariRendererModifiedTime <= this->AnariRendererUpdatedTime)
  {
    return;
  }

  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariRenderer = this->Internal->AnariRenderer->GetHandle();

  double* bg = ren->GetBackground();
  double bgAlpha = ren->GetBackgroundAlpha();

  if (!ren->GetGradientBackground())
  {
    float bgColor[4] = { static_cast<float>(bg[0]), static_cast<float>(bg[1]),
      static_cast<float>(bg[2]), static_cast<float>(bgAlpha) };

    anari::setParameter(anariDevice, anariRenderer, "background", bgColor);
  }
  else
  {
    double* topbg = ren->GetBackground2();
    constexpr int IMAGE_SIZE = 128;

    vtkNew<vtkColorTransferFunction> colorTF;
    colorTF->AddRGBPoint(0, bg[0], bg[1], bg[2]);
    colorTF->AddRGBPoint(IMAGE_SIZE, topbg[0], topbg[1], topbg[2]);

    auto gradientArray = anari::newArray2D(anariDevice, ANARI_FLOAT32_VEC4, 1, IMAGE_SIZE + 1);
    auto* gradientColors = anari::map<vec4>(anariDevice, gradientArray);

    for (int i = 0; i <= IMAGE_SIZE; i++)
    {
      double* color = colorTF->GetColor(i);

      gradientColors[i] = vec4{ static_cast<float>(color[0]), static_cast<float>(color[1]),
        static_cast<float>(color[2]), static_cast<float>(bgAlpha) };
    }

    anari::unmap(anariDevice, gradientArray);
    anari::setAndReleaseParameter(anariDevice, anariRenderer, "background", gradientArray);
    anari::commitParameters(anariDevice, anariRenderer);
  }

  anari::commitParameters(anariDevice, anariRenderer);

  this->AnariRendererUpdatedTime = this->AnariRendererModifiedTime;
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::InitAnariWorld()
{
  if (this->Internal->AnariWorld != nullptr)
  {
    return;
  }

  auto anariDevice = this->GetDevice()->GetHandle();

  auto anariWorld = anari::newObject<anari::World>(anariDevice);
  this->Internal->AnariWorld = anariWorld;
  anari::setParameter(anariDevice, anariWorld, "name", "vtk_world");
  anari::commitParameters(anariDevice, anariWorld);

  auto anariFrame = this->Internal->AnariFrame;
  anari::setParameter(anariDevice, anariFrame, "world", this->Internal->AnariWorld);
  anari::commitParameters(anariDevice, anariFrame);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::UpdateAnariFrameSize()
{
  const uvec2 frameSize = { static_cast<uint32_t>(this->Size[0]),
    static_cast<uint32_t>(this->Size[1]) };
  const size_t totalSize = this->Size[0] * this->Size[1];
  if ((uint32_t)this->Internal->ImageX == frameSize[0] &&
    (uint32_t)this->Internal->ImageY == frameSize[1] && !this->Internal->ColorBuffer.empty() &&
    !this->Internal->DepthBuffer.empty() &&
    this->Internal->ColorBuffer.size() == totalSize * sizeof(float) &&
    this->Internal->DepthBuffer.size() == totalSize)
  {
    return;
  }

  this->Internal->ImageX = frameSize[0];
  this->Internal->ImageY = frameSize[1];

  this->Internal->ColorBuffer.resize(totalSize * sizeof(float));
  this->Internal->DepthBuffer.resize(totalSize);

  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariFrame = this->Internal->AnariFrame;
  anari::setParameter(anariDevice, anariFrame, "size", frameSize);
  anari::commitParameters(anariDevice, anariFrame);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::UpdateAnariLights()
{
  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariWorld = this->Internal->AnariWorld;
  const auto& lightState = this->Internal->AnariLights;

  if (!lightState.empty())
  {
    for (size_t i = 0; i < lightState.size(); i++)
    {
      std::string lightName = "vtk_light_" + vtk::to_string(i);
      anari::setParameter(anariDevice, lightState[i], "name", lightName.c_str());
      anari::commitParameters(anariDevice, lightState[i]);
    }

    anari::setParameterArray1D(
      anariDevice, anariWorld, "light", lightState.data(), lightState.size());
  }
  else
  {
    vtkWarningMacro(<< "No lights set on world.");
    anari::unsetParameter(anariDevice, anariWorld, "light");
  }

  anari::commitParameters(anariDevice, anariWorld);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::UpdateAnariSurfaces()
{
  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariWorld = this->Internal->AnariWorld;
  const auto& surfaceState = this->Internal->AnariSurfaces;

  if (!surfaceState.empty())
  {
    for (size_t i = 0; i < surfaceState.size(); i++)
    {
      anari::commitParameters(anariDevice, surfaceState[i]);
    }

    anari::setParameterArray1D(
      anariDevice, anariWorld, "surface", surfaceState.data(), surfaceState.size());
  }
  else
  {
    anari::unsetParameter(anariDevice, anariWorld, "surface");
  }

  anari::commitParameters(anariDevice, anariWorld);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::UpdateAnariVolumes()
{
  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariWorld = this->Internal->AnariWorld;
  const auto& volumeState = this->Internal->AnariVolumes;

  if (!volumeState.empty())
  {
    for (size_t i = 0; i < volumeState.size(); i++)
    {
      std::string volumeName = "vtk_volume_" + vtk::to_string(i);
      anari::setParameter(anariDevice, volumeState[i], "name", volumeName.c_str());
      anari::commitParameters(anariDevice, volumeState[i]);
    }

    anari::setParameterArray1D(
      anariDevice, anariWorld, "volume", volumeState.data(), volumeState.size());
  }
  else
  {
    anari::unsetParameter(anariDevice, anariWorld, "volume");
  }

  anari::commitParameters(anariDevice, anariWorld);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::DebugOutputWorldBounds()
{
  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariWorld = this->Internal->AnariWorld;

  // Get world bounds
  float worldBounds[6];
  if (anariGetProperty(anariDevice, anariWorld, "bounds", ANARI_FLOAT32_BOX3, worldBounds,
        sizeof(worldBounds), ANARI_WAIT))
  {
    vtkDebugMacro(<< "[ANARI] World Bounds: "
                  << "{" << worldBounds[0] << ", " << worldBounds[1] << ", " << worldBounds[2]
                  << "}, "
                  << "{" << worldBounds[3] << ", " << worldBounds[4] << ", " << worldBounds[5]
                  << "}");
  }
  else
  {
    vtkWarningMacro(<< "[ANARI] World bounds not returned");
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::ResetReservedPropIds()
{
  this->Internal->MaxPropId = 0;
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::CopyAnariFrameBufferData()
{
  int totalSize = this->Size[0] * this->Size[1];

  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariFrame = this->Internal->AnariFrame;

  float duration = 0.0f;
  anari::getProperty(anariDevice, anariFrame, "duration", duration, ANARI_NO_WAIT);

  vtkDebugMacro(<< "Rendered frame in " << duration * 1000.0f << " ms");

  // Color buffer
  auto renderedFrame = anari::map<uint32_t>(anariDevice, anariFrame, "channel.color");

  if (renderedFrame.data != nullptr)
  {
    totalSize = renderedFrame.width * renderedFrame.height;
    this->Internal->ColorBuffer.resize(totalSize * sizeof(uint32_t));
    memcpy(this->Internal->ColorBuffer.data(), renderedFrame.data, totalSize * sizeof(uint32_t));
  }
  else
  {
    vtkWarningMacro(<< "Color buffer is null");
    memset(this->Internal->ColorBuffer.data(), 255, totalSize * 4);
  }

  anari::unmap(anariDevice, anariFrame, "channel.color");

  // Depth Buffer
  auto mappedDepthBuffer = anari::map<float>(anariDevice, anariFrame, "channel.depth");

  if (mappedDepthBuffer.data != nullptr)
  {
    vtkCamera* cam = vtkRenderer::SafeDownCast(this->Renderable)->GetActiveCamera();
    double* clipValues = cam->GetClippingRange();
    double clipMin = clipValues[0];
    double clipMax = clipValues[1];
    double clipDiv = 1.0 / (clipMax - clipMin);

    const float* depthBuffer = mappedDepthBuffer.data;   // s
    float* zBuffer = this->Internal->DepthBuffer.data(); // d

    for (int i = 0; i < totalSize; i++)
    {
      // *d = (*s < clipMin ? 1.0 : (*s - clipMin) * clipDiv);
      zBuffer[i] = (depthBuffer[i] < clipMin ? 1.0f : (depthBuffer[i] - clipMin) * clipDiv);
    }
  }
  else
  {
    vtkWarningMacro(<< "Depth buffer is null");
    memset(this->Internal->DepthBuffer.data(), 0, totalSize * sizeof(float));
  }

  anari::unmap(anariDevice, anariFrame, "channel.depth");

  this->Internal->ObjectIdBuffer.clear();
  this->Internal->PrimitiveIdBuffer.clear();
  if (this->Internal->IdChannelsRequested)
  {
    auto objectIds = anari::map<uint32_t>(anariDevice, anariFrame, "channel.objectId");
    auto primitiveIds = anari::map<uint32_t>(anariDevice, anariFrame, "channel.primitiveId");
    if (objectIds.data != nullptr && primitiveIds.data != nullptr &&
      objectIds.pixelType == ANARI_UINT32 && primitiveIds.pixelType == ANARI_UINT32)
    {
      this->Internal->ObjectIdBuffer.assign(objectIds.data, objectIds.data + totalSize);
      this->Internal->PrimitiveIdBuffer.assign(primitiveIds.data, primitiveIds.data + totalSize);
    }
    else
    {
      vtkWarningMacro(<< "Id buffers are not available");
    }
    anari::unmap(anariDevice, anariFrame, "channel.objectId");
    anari::unmap(anariDevice, anariFrame, "channel.primitiveId");
  }
}

//----------------------------------------------------------------------------
bool vtkAnariSceneGraph::RequestAnariIdChannels()
{
  if (this->Internal->IdChannelsRequested)
  {
    return true;
  }

  const auto& extensions = this->GetDevice()->GetExtensions();
  if (!extensions.ANARI_KHR_FRAME_CHANNEL_OBJECT_ID ||
    !extensions.ANARI_KHR_FRAME_CHANNEL_PRIMITIVE_ID)
  {
    this->WarningMacroOnce(
      this, "does not render object and primitive ids, which hardware selection needs.");
    return false;
  }

  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariFrame = this->Internal->AnariFrame;
  anari::setParameter(anariDevice, anariFrame, "channel.objectId", ANARI_UINT32);
  anari::setParameter(anariDevice, anariFrame, "channel.primitiveId", ANARI_UINT32);
  anari::commitParameters(anariDevice, anariFrame);
  this->Internal->IdChannelsRequested = true;
  return true;
}

//----------------------------------------------------------------------------
bool vtkAnariSceneGraph::RenderSelectionBuffer(
  vtkHardwareSelector* selector, vtkProp** propArray, int propArrayCount)
{
  const size_t numPixels = static_cast<size_t>(this->Size[0]) * this->Size[1];
  auto& buffer = this->Internal->SelectionBuffer;
  buffer.assign(numPixels * 4, 0);
  for (size_t i = 0; i < numPixels; i++)
  {
    buffer[i * 4 + 3] = 255;
  }

  const std::map<vtkProp*, int> propIds = selector->RegisterProps(propArray, propArrayCount);

  const auto& objectIds = this->Internal->ObjectIdBuffer;
  const auto& primitiveIds = this->Internal->PrimitiveIdBuffer;
  if (objectIds.size() != numPixels || primitiveIds.size() != numPixels)
  {
    return false;
  }
  if (selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS &&
    !selector->GetActorPassOnly())
  {
    this->WarningMacroOnce(this, "does not identify points, the selection of points is empty.");
    return false;
  }

  const int pass = selector->GetCurrentPass();
  const auto& targets = this->Internal->SelectionTargets;
  const vtkAnariSceneGraphInternals::SelectionTarget* target = nullptr;
  uint32_t targetId = 0;
  int propId = -1;
  vtkIdType maximumCell = 0;
  for (size_t i = 0; i < numPixels; i++)
  {
    if (objectIds[i] != targetId)
    {
      targetId = objectIds[i];
      target = nullptr;
      if (targetId >= 1 && targetId <= targets.size())
      {
        auto found = propIds.find(targets[targetId - 1].Prop.GetPointer());
        if (found != propIds.end())
        {
          target = &targets[targetId - 1];
          propId = found->second;
        }
      }
    }
    if (!target)
    {
      continue;
    }

    const auto& info = target->Info;
    vtkIdType cell = 0;
    if (target->HasCells)
    {
      cell = primitiveIds[i];
      if (info.Cells && primitiveIds[i] < info.Cells->size())
      {
        cell = (*info.Cells)[primitiveIds[i]];
      }
      cell += info.CellOffset;
    }

    vtkIdType value = 0;
    switch (pass)
    {
      case vtkHardwareSelector::ACTOR_PASS:
        value = propId + 1;
        break;
      case vtkHardwareSelector::COMPOSITE_INDEX_PASS:
        value = info.CompositeIndex;
        if (info.CompositeIds && cell < info.CompositeIds->GetNumberOfTuples())
        {
          value = static_cast<vtkIdType>(info.CompositeIds->GetComponent(cell, 0));
        }
        break;
      case vtkHardwareSelector::PROCESS_PASS:
        value = selector->GetProcessID() + 1;
        break;
      case vtkHardwareSelector::CELL_ID_LOW24:
      case vtkHardwareSelector::CELL_ID_HIGH24:
        if (info.CellIds && cell < info.CellIds->GetNumberOfTuples())
        {
          cell = static_cast<vtkIdType>(info.CellIds->GetComponent(cell, 0));
        }
        maximumCell = std::max(maximumCell, cell);
        value = pass == vtkHardwareSelector::CELL_ID_LOW24 ? cell : cell >> 24;
        break;
      default:
        break;
    }
    buffer[i * 4] = value & 0xff;
    buffer[i * 4 + 1] = (value >> 8) & 0xff;
    buffer[i * 4 + 2] = (value >> 16) & 0xff;
  }
  selector->UpdateMaximumCellId(maximumCell);
  return true;
}

//------------------------------------------------------------------------------
const unsigned char* vtkAnariSceneGraph::GetSelectionBuffer()
{
  return this->Internal->SelectionBuffer.data();
}

//----------------------------------------------------------------------------
#define RENDERER_NODE_PARAM_SET_DEFINITION(FCN, PARAM, TYPE)                                       \
  void vtkAnariSceneGraph::Set##FCN(vtkRenderer* r, TYPE v)                                        \
  {                                                                                                \
    if (!r)                                                                                        \
    {                                                                                              \
      return;                                                                                      \
    }                                                                                              \
                                                                                                   \
    vtkInformation* info = r->GetInformation();                                                    \
    info->Set(vtkAnariSceneGraph::PARAM(), v);                                                     \
  }

RENDERER_NODE_PARAM_SET_DEFINITION(AccumulationCount, ACCUMULATION_COUNT, int)
RENDERER_NODE_PARAM_SET_DEFINITION(CompositeOnGL, COMPOSITE_ON_GL, int)

//----------------------------------------------------------------------------
#define RENDERER_NODE_PARAM_GET_DEFINITION(FCN, PARAM, TYPE, DEFAULT_VALUE)                        \
  TYPE vtkAnariSceneGraph::Get##FCN(vtkRenderer* r)                                                \
  {                                                                                                \
    if (!r)                                                                                        \
    {                                                                                              \
      return DEFAULT_VALUE;                                                                        \
    }                                                                                              \
                                                                                                   \
    vtkInformation* info = r->GetInformation();                                                    \
                                                                                                   \
    if (info && info->Has(vtkAnariSceneGraph::PARAM()))                                            \
    {                                                                                              \
      return info->Get(vtkAnariSceneGraph::PARAM());                                               \
    }                                                                                              \
                                                                                                   \
    return DEFAULT_VALUE;                                                                          \
  }

RENDERER_NODE_PARAM_GET_DEFINITION(AccumulationCount, ACCUMULATION_COUNT, int, 1)
RENDERER_NODE_PARAM_GET_DEFINITION(CompositeOnGL, COMPOSITE_ON_GL, int, 0)

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::SetCamera(anari::Camera camera)
{
  auto d = this->GetDevice()->GetHandle();
  auto f = this->Internal->AnariFrame;
  if (d && f)
  {
    anari::setParameter(d, f, "camera", camera);
    anari::commitParameters(d, f);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::AddLight(anari::Light light)
{
  if (light != nullptr)
  {
    this->Internal->AnariLights.emplace_back(light);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::AddSurface(anari::Surface surface)
{
  this->AddSurface(surface, SelectionInfo());
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::AddSurface(anari::Surface surface, const SelectionInfo& selectionInfo)
{
  if (surface != nullptr)
  {
    const uint32_t id = this->Internal->AddSelectionTarget(selectionInfo, true);
    anari::setParameter(this->GetDevice()->GetHandle(), surface, "id", id);
    this->Internal->AnariSurfaces.push_back(surface);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::AddVolume(anari::Volume volume)
{
  this->AddVolume(volume, nullptr);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::AddVolume(anari::Volume volume, vtkProp* prop)
{
  if (volume != nullptr)
  {
    SelectionInfo selectionInfo;
    selectionInfo.Prop = prop;
    const uint32_t id = this->Internal->AddSelectionTarget(selectionInfo, false);
    anari::setParameter(this->GetDevice()->GetHandle(), volume, "id", id);
    this->Internal->AnariVolumes.emplace_back(volume);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::Traverse(int operation)
{
  if (operation == operation_type::render)
  {
    this->Apply(operation, true);
    if (this->AnariSceneConstructedMTime < this->AnariSceneStructureModifiedMTime)
    {
      this->Internal->AnariLights.clear();
      this->Internal->AnariVolumes.clear();
      this->Internal->AnariSurfaces.clear();
      this->Internal->SelectionTargets.clear();
      for (auto val : this->Children)
      {
        val->Traverse(operation);
      }
      this->UpdateAnariLights();
      this->UpdateAnariSurfaces();
      this->UpdateAnariVolumes();
      this->AnariSceneConstructedMTime = this->AnariSceneStructureModifiedMTime;
    }
    this->Apply(operation, false);
  }
  else
  {
    this->Superclass::Traverse(operation);
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::Invalidate(bool prepass)
{
  if (prepass)
  {
    this->RenderTime = 0;
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::Build(bool prepass)
{
  vtkAnariProfiling startProfiling("vtkAnariSceneGraph::Build", vtkAnariProfiling::BLUE);

  if (prepass)
  {
    vtkRenderer* aren = vtkRenderer::SafeDownCast(this->Renderable);

    this->ResetReservedPropIds(); // Make sure the prop ids are reset before rendering

    // make sure we have a camera
    if (!(aren->IsActiveCameraCreated()))
    {
      aren->ResetCamera();
    }

    // Nothing else sets the renderer's lights up on an ANARI render:
    // vtkOpenGLRenderer::DeviceRender() does that work only when it draws the
    // scene itself, vtkAnariPass takes the place of that code, and
    // vtkAnariRenderWindow replaces the render entirely. Without this a scene
    // that relies on the automatically created headlight reaches ANARI with no
    // light at all, and headlights and camera lights keep the geometry they
    // had when the first frame was drawn, so the scene goes dark as soon as
    // the camera is rotated away from where it started.
    if (aren->GetLights()->GetNumberOfItems() == 0)
    {
      aren->CreateLight();
    }

    if (aren->GetLightFollowCamera())
    {
      aren->UpdateLightsGeometryToFollowCamera();
    }
    if (aren->GetLights()->GetMTime() > this->AnariSceneConstructedMTime)
    {
      this->InvalidateSceneStructure();
    }
  }

  this->Superclass::Build(prepass);
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::Render(bool prepass)
{
  vtkAnariProfiling startProfiling("vtkAnariSceneGraph::Render", vtkAnariProfiling::BLUE);

  vtkRenderer* ren = this->GetRenderer();
  if (this->Internal->OnlyUpdateWorld || prepass || !ren)
  {
    return;
  }

  this->Internal->CompositeOnGL = (this->GetCompositeOnGL(ren) != 0);
  this->SetupAnariRendererParameters(ren);
  this->UpdateAnariFrameSize();

  // Render frame
  auto anariDevice = this->GetDevice()->GetHandle();
  auto anariFrame = this->Internal->AnariFrame;
  const bool selecting = ren->GetSelector() != nullptr && this->RequestAnariIdChannels();
  int accumulationCount = selecting ? 1 : this->GetAccumulationCount(ren);
  for (int i = 0; i < accumulationCount; i++)
  {
    anari::render(anariDevice, anariFrame);
  }

  anari::wait(anariDevice, anariFrame);

  CopyAnariFrameBufferData();
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::WriteLayer(
  unsigned char* buffer, float* Z, int buffx, int buffy, int layer)
{
  vtkAnariProfiling startProfiling("vtkAnariSceneGraph::WriteLayer", vtkAnariProfiling::BLUE);
  unsigned char* colorBuffer = this->Internal->ColorBuffer.data();
  float* zBuffer = this->Internal->DepthBuffer.data();

  if (layer == 0)
  {
    for (int j = 0; j < buffy && j < this->Size[1]; j++)
    {
      unsigned char* iptr = colorBuffer + j * this->Size[0] * 4;
      float* zptr = zBuffer + j * this->Size[0];

      unsigned char* optr = buffer + j * buffx * 4;
      float* ozptr = Z + j * buffx;

      for (int i = 0; i < buffx && i < this->Size[0]; i++)
      {
        // copy 4 color channels
        *optr++ = *iptr++;
        *optr++ = *iptr++;
        *optr++ = *iptr++;
        *optr++ = *iptr++;

        // copy depth values
        *ozptr++ = *zptr++;
      }
    }
  }
  else
  {
    for (int j = 0; j < buffy && j < this->Size[1]; j++)
    {
      unsigned char* iptr = colorBuffer + j * this->Size[0] * 4;
      float* zptr = zBuffer + j * this->Size[0];

      unsigned char* optr = buffer + j * buffx * 4;
      float* ozptr = Z + j * buffx;

      for (int i = 0; i < buffx && i < this->Size[0]; i++)
      {
        if (*zptr < 1.0)
        {
          if (this->Internal->CompositeOnGL)
          {
            unsigned char a = (*(iptr + 3));
            float A = static_cast<float>(a) / 255.0f;

            for (int h = 0; h < 3; h++)
            {
              *optr = static_cast<uint8_t>(((float)*iptr) * (A) + ((float)*optr) * (1 - A));
              optr++;
              iptr++;
            }

            *optr++ = *iptr++;
          }
          else
          {
            *optr++ = *iptr++;
            *optr++ = *iptr++;
            *optr++ = *iptr++;
            *optr++ = *iptr++;
          }

          *ozptr = *zptr;
        }
        else
        {
          optr += 4;
          iptr += 4;
        }

        ozptr++;
        zptr++;
      }
    }
  }
}

//----------------------------------------------------------------------------
void vtkAnariSceneGraph::SetUpdateWorldOnly(bool onlyUpdateWorld)
{
  this->Internal->OnlyUpdateWorld = onlyUpdateWorld;
}

//------------------------------------------------------------------------------
vtkRenderer* vtkAnariSceneGraph::GetRenderer()
{
  return vtkRenderer::SafeDownCast(this->GetRenderable());
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkAnariDevice> vtkAnariSceneGraph::GetDevice() const
{
  return this->Internal->AnariDevice;
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkAnariRenderer> vtkAnariSceneGraph::GetAnariRenderer() const
{
  return this->Internal->AnariRenderer;
}

//------------------------------------------------------------------------------
const unsigned char* vtkAnariSceneGraph::GetBuffer()
{
  return this->Internal->ColorBuffer.data();
}

//------------------------------------------------------------------------------
unsigned char* vtkAnariSceneGraph::GetWritableBuffer()
{
  return this->Internal->ColorBuffer.empty() ? nullptr : this->Internal->ColorBuffer.data();
}

//------------------------------------------------------------------------------
const float* vtkAnariSceneGraph::GetZBuffer()
{
  return this->Internal->DepthBuffer.data();
}

//------------------------------------------------------------------------------
void vtkAnariSceneGraph::InvalidateSceneStructure()
{
  this->AnariSceneStructureModifiedMTime.Modified();
}

//------------------------------------------------------------------------------
void vtkAnariSceneGraph::SetMaterialLibrary(vtkRenderMaterialLibrary* value, vtkRenderer* renderer)
{
  if (!renderer)
  {
    return;
  }
  vtkInformation* info = renderer->GetInformation();
  info->Set(vtkAnariSceneGraph::MATERIAL_LIBRARY(), value);
}

//------------------------------------------------------------------------------
vtkRenderMaterialLibrary* vtkAnariSceneGraph::GetMaterialLibrary(vtkRenderer* renderer)
{
  if (!renderer)
  {
    return nullptr;
  }
  vtkInformation* info = renderer->GetInformation();
  if (info && info->Has(vtkAnariSceneGraph::MATERIAL_LIBRARY()))
  {
    vtkObjectBase* obj = info->Get(vtkAnariSceneGraph::MATERIAL_LIBRARY());
    return vtkRenderMaterialLibrary::SafeDownCast(obj);
  }
  return nullptr;
}

//------------------------------------------------------------------------------
int vtkAnariSceneGraph::ReservePropId()
{
  return this->Internal->MaxPropId++;
}

//------------------------------------------------------------------------------
void vtkAnariSceneGraph::SetAnariDevice(vtkAnariDevice* ad)
{
  vtkRenderer* renderer = GetRenderer();
  if (!renderer)
  {
    vtkErrorMacro(<< "Null vtkRenderer in vtkAnariSceneGraph::SetAnariDevice()");
    return;
  }

  if (this->Internal->AnariDevice != nullptr)
  {
    vtkErrorMacro(<< "vtkAnariSceneGraph::SetAnariDevice() called too many times");
  }

  if (!ad)
  {
    vtkErrorMacro(<< "Trying to set null anari device");
    return;
  }

  this->IssuedWarnings.clear();
  this->Internal->AnariDevice = ad;
  this->InitAnariFrame(renderer);
  this->InitAnariWorld();

  this->AnariRendererModifiedTime.Modified();
}

//------------------------------------------------------------------------------
void vtkAnariSceneGraph::SetAnariRenderer(vtkAnariRenderer* renderer)
{
  if (!this->Internal->AnariDevice)
  {
    return;
  }

  this->Internal->AnariRenderer = renderer;

  if (!this->Internal->AnariFrame)
  {
    return;
  }

  anari::Device device = this->GetDevice()->GetHandle();
  auto frame = this->Internal->AnariFrame;
  if (renderer->GetHandle())
    anari::setParameter(device, frame, "renderer", renderer->GetHandle());
  else
    anari::unsetParameter(device, frame, "renderer");
  anari::commitParameters(device, frame);
  this->Internal->PublishedRenderer = renderer->GetHandle();

  this->AnariRendererModifiedTime.Modified();
}

//------------------------------------------------------------------------------
void vtkAnariSceneGraph::WarningMacroOnce(
  vtkSmartPointer<vtkObject> caller, const std::string& warning)
{
  if (!this->Internal->AnariDevice || !caller)
  {
    return;
  }
  std::string classname(caller->GetClassName());
  auto warnFound = this->IssuedWarnings.find(classname);
  bool issueWarn = true;
  if (warnFound != this->IssuedWarnings.end())
  {
    auto warnvec = warnFound->second;
    for (auto iter = warnvec.begin(); iter != warnvec.end(); ++iter)
    {
      if ((*iter) == warning)
      {
        issueWarn = false;
        break;
      }
    }
  }
  if (issueWarn)
  {
    vtkSmartPointer<vtkRenderer> ren = this->GetRenderer();
    std::string library = this->Internal->AnariDevice->GetAnariLibraryName();
    std::string device = this->Internal->AnariDevice->GetAnariDeviceName();
    vtkWarningMacro(<< "ANARI back-end " << this << " " << library << ":" << device << " "
                    << warning);
    this->IssuedWarnings[classname].push_back(warning);
  }
}

VTK_ABI_NAMESPACE_END
