// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUImageResliceMapperInternals.h"

#include "Private/vtkWebGPUHelpersPrivate.h"

#include "vtkAbstractImageInterpolator.h"
#include "vtkAssembly.h"
#include "vtkCamera.h"
#include "vtkColorTransferFunction.h"
#include "vtkDataArray.h"
#include "vtkDoubleArray.h"
#include "vtkFloatArray.h"
#include "vtkHardwareSelector.h"
#include "vtkImageData.h"
#include "vtkImageProperty.h"
#include "vtkImageResliceToColors.h"
#include "vtkImageSlice.h"
#include "vtkImageStack.h"
#include "vtkLookupTable.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPlaneCollection.h"
#include "vtkPointData.h"
#include "vtkPoints.h"
#include "vtkProp3DCollection.h"
#include "vtkPropAssembly.h"
#include "vtkPropCollection.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include "ImageResliceMapper.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// These mirror the constants of ImageResliceMapper.wgsl.
constexpr std::uint32_t MaxPolygonPoints = 32;
constexpr std::uint32_t MaxSlabSamples = 4096;
constexpr std::uint32_t MaxClippingPlanes = 6;
// A fan for the polygon and two triangles per edge for the background around it.
constexpr std::uint32_t VertexCount = 3 * (MaxPolygonPoints - 2) + 6 * MaxPolygonPoints;

constexpr std::uint32_t InterpolationNearest = 0;
constexpr std::uint32_t InterpolationLinear = 1;
constexpr std::uint32_t InterpolationCubic = 2;

constexpr std::uint32_t ColorShiftScale = 0;
constexpr std::uint32_t ColorTableComponent = 1;
constexpr std::uint32_t ColorTableMagnitude = 2;

constexpr std::uint32_t FlagBackground = 1;
constexpr std::uint32_t FlagCheckerboard = 2;
constexpr std::uint32_t FlagBacking = 4;
constexpr std::uint32_t FlagImage = 8;
constexpr std::uint32_t FlagInterpolatedTable = 16;
constexpr std::uint32_t FlagBackgroundFromReslice = 32;

// vtkInterpolationMath adds this to a position before taking its floor, and
// vtkAbstractImageInterpolator never uses a smaller tolerance for its bounds.
constexpr double FloorTolerance = 7.62939453125e-06;

// The background reaches this many times further from the middle of the polygon than the
// polygon does.
constexpr double BackgroundScale = 1e5;

// After the entries of a table come the colors for values below its range, above it, and NaN.
constexpr std::uint32_t TableExtraTexels = 3;

// Voxels are uploaded a few slices at a time so that the copy the implementation makes of each
// upload stays small.
constexpr std::size_t UploadChunkBytes = 32 * 1024 * 1024;
// The tolerance of vtkImageMapper3D::CheckerboardRGBA(), in pixels.
constexpr double CheckerboardTolerance = 7.62939453125e-06;

// vtkMatrix4x4 stores rows, WGSL reads columns.
void CopyTransposed(const double matrix[16], float output[16])
{
  for (int row = 0; row < 4; ++row)
  {
    for (int column = 0; column < 4; ++column)
    {
      output[4 * column + row] = static_cast<float>(matrix[4 * row + column]);
    }
  }
}

// The draw call that was last prepared for each renderer, by any mapper. The pointers are only
// compared, never followed.
std::mutex LastPreparedMutex;
std::map<const void*, const void*>& LastPrepared()
{
  static std::map<const void*, const void*> lastPrepared;
  return lastPrepared;
}

// Forget a draw call that is about to go.
void ForgetDrawCall(const void* renderer, const void* pass)
{
  std::lock_guard<std::mutex> lock(LastPreparedMutex);
  auto& lastPrepared = LastPrepared();
  const auto found = lastPrepared.find(renderer);
  if (found != lastPrepared.end() && found->second == pass)
  {
    lastPrepared.erase(found);
  }
}

// A render bundle retains what its draw calls use. Before a draw call the bundle of a
// renderer holds is destroyed, the bundle has to go, or it would go on drawing it.
void DropFromBundle(vtkRenderer* renderer, bool recorded)
{
  // The cast fails while the renderer is being destroyed, when there is no bundle left.
  auto* wgpuRenderer = recorded ? vtkWebGPURenderer::SafeDownCast(renderer) : nullptr;
  if (wgpuRenderer != nullptr)
  {
    wgpuRenderer->InvalidateBundle();
  }
}

// Close \a count error scopes of the device and say whether all of them were free of errors.
// This waits for the device, so it is for what happens rarely, as creating a texture does.
bool PopErrorScopes(vtkWebGPUConfiguration* configuration, int count)
{
  bool success = true;
  for (int scope = 0; scope < count; ++scope)
  {
    struct Result
    {
      bool Done = false;
      bool Success = false;
    } result;
    WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.userdata1 = &result;
    callback.callback =
      [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView, void* data, void*)
    {
      auto* output = static_cast<Result*>(data);
      output->Success = status == WGPUPopErrorScopeStatus_Success && type == WGPUErrorType_NoError;
      output->Done = true;
    };
    wgpuDevicePopErrorScope(configuration->GetDevice(), callback);
    while (!result.Done)
    {
      configuration->ProcessEvents();
    }
    success &= result.Success;
  }
  return success;
}

// Whether a prop of the renderer is, or holds, the prop a mapper is called for. This runs while
// the renderer traverses its props, so it must not touch the assembly paths, which an assembly
// may rebuild under its own loop when asked for them. The collections of parts are safe to read.
bool Holds(vtkProp* container, vtkProp* target)
{
  if (container == nullptr || container == target)
  {
    return container == target;
  }
  // A prop that draws through others registers itself as their consumer. That covers the ones
  // that keep no collection of parts, as vtkLODProp3D with its levels of detail.
  if (target != nullptr && target->IsConsumer(container))
  {
    return true;
  }
  if (auto* stack = vtkImageStack::SafeDownCast(container))
  {
    return stack->HasImage(vtkImageSlice::SafeDownCast(target)) != 0;
  }
  vtkCollection* parts = nullptr;
  if (auto* assembly = vtkAssembly::SafeDownCast(container))
  {
    parts = assembly->GetParts();
  }
  else if (auto* propAssembly = vtkPropAssembly::SafeDownCast(container))
  {
    parts = propAssembly->GetParts();
  }
  if (parts == nullptr)
  {
    return false;
  }
  vtkCollectionSimpleIterator iterator;
  parts->InitTraversal(iterator);
  while (vtkObject* part = parts->GetNextItemAsObject(iterator))
  {
    if (Holds(vtkProp::SafeDownCast(part), target))
    {
      return true;
    }
  }
  return false;
}

const char* ShaderTypeOf(int kind)
{
  switch (kind)
  {
    case 1:
      return "i32";
    case 2:
      return "u32";
    default:
      return "f32";
  }
}
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::vtkInternals(vtkWebGPUImageResliceMapper* self)
  : Self(self)
{
  this->RendererObserver->SetCallback(vtkInternals::RendererStartCallback);
  this->RendererObserver->SetClientData(this);
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::~vtkInternals()
{
  this->ReleaseGraphicsResources(nullptr);
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::ForgetPasses()
{
  for (const auto& pass : this->Passes)
  {
    ForgetDrawCall(std::get<0>(pass.first), &pass.second);
    DropFromBundle(pass.second.Renderer, pass.second.RecordedGeneration != 0);
  }
  this->Passes.clear();
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::FollowCommandEncoder(
  vtkWebGPURenderWindow* window)
{
  // The window finishes its command encoder and makes another one when it submits a frame.
  // So does a renderer whose occlusion culler draws some props ahead of the others, between
  // preparing the draw calls and recording them.
  const WGPUCommandEncoder open = window->GetCommandEncoder();
  if (this->EncoderCount == 0 || static_cast<WGPUCommandEncoder>(this->OpenEncoder) != open)
  {
    this->OpenEncoder =
      open != nullptr ? vtkWebGPU::CommandEncoder::Reference(open) : vtkWebGPU::CommandEncoder();
    ++this->EncoderCount;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::MarkRead(
  vtkWebGPURenderWindow* window, vtkImageSlice* prop)
{
  this->FollowCommandEncoder(window);
  this->VolumeReadFor = this->EncoderCount;
  const auto table = this->Tables.find(prop);
  if (table != this->Tables.end())
  {
    table->second.ReadFor = this->EncoderCount;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::ReleaseGraphicsResources(vtkWindow* window)
{
  for (auto device = this->Devices.begin(); device != this->Devices.end();)
  {
    if (window == nullptr || static_cast<vtkWindow*>(device->first) == window)
    {
      device->second.ForgetPasses();
      device = this->Devices.erase(device);
    }
    else
    {
      ++device;
    }
  }
  for (auto state = this->Renderers.begin(); state != this->Renderers.end();)
  {
    vtkRenderer* renderer = state->second.Renderer;
    if (renderer == nullptr || window == nullptr || renderer->GetVTKWindow() == window)
    {
      if (renderer != nullptr && state->second.ObserverTag != 0)
      {
        renderer->RemoveObserver(state->second.ObserverTag);
      }
      state = this->Renderers.erase(state);
    }
    else
    {
      ++state;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::ReleaseProp(
  vtkRenderer* renderer, vtkImageSlice* prop)
{
  for (auto& device : this->Devices)
  {
    auto& passes = device.second.Passes;
    bool drawnElsewhere = false;
    for (auto pass = passes.begin(); pass != passes.end();)
    {
      if (std::get<1>(pass->first) != prop)
      {
        ++pass;
      }
      else if (std::get<0>(pass->first) == renderer)
      {
        ForgetDrawCall(renderer, &pass->second);
        DropFromBundle(pass->second.Renderer, pass->second.RecordedGeneration != 0);
        pass = passes.erase(pass);
      }
      else
      {
        drawnElsewhere = true;
        ++pass;
      }
    }
    if (!drawnElsewhere)
    {
      device.second.Tables.erase(prop);
    }
    if (passes.empty())
    {
      // Nothing draws the image on the GPU in this window any more, as when UseGPUReslice was
      // turned off. The texture can be the largest thing the device holds, so it does not wait
      // for ReleaseGraphicsResources(). The image is uploaded again if a prop comes back.
      device.second.ReleaseVolume();
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::ReleaseVolume()
{
  // Released, not destroyed: a draw call that a renderer encoded earlier in this frame may still
  // name the texture. See UpdateVolumeTexture(). What the device refused is remembered.
  this->VolumeView = nullptr;
  this->VolumeTexture = nullptr;
  this->Format = VolumeFormat();
  std::fill_n(this->VolumeDimensions, 3, 0);
  std::fill_n(this->TextureDimensions, 3, 0);
  this->VolumeComponents = 0;
  this->UploadedScalars = nullptr;
  this->UploadTime = 0;
  this->VolumeReadFor = 0;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::IsDrawn(const PassResources& pass) const
{
  // A prop that is hidden, or that its renderer no longer draws, as one taken out of it, does
  // not use the texture now, though its draw call stays until the prop or the renderer goes.
  vtkImageSlice* prop = pass.Prop;
  vtkProp* owner = pass.Owner;
  if (pass.Renderer == nullptr || prop == nullptr || !prop->GetVisibility() ||
    (owner != nullptr && !owner->GetVisibility()))
  {
    return false;
  }
  const auto state = this->Renderers.find(pass.Renderer);
  return state != this->Renderers.end() && pass.PreparedFrame + 1 >= state->second.Frame;
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::DropReplacedDevices()
{
  // vtkWebGPURenderWindow::SetWGPUConfiguration() gives a window another device and releases
  // the props its renderers hold at that moment. A slice that is out of its vtkImageStack, or
  // out of the renderer, at that moment is not among them. Nothing made with the previous
  // device can be used with the new one, not even to write a buffer.
  for (auto device = this->Devices.begin(); device != this->Devices.end();)
  {
    vtkWebGPURenderWindow* window = device->second.Window;
    vtkWebGPUConfiguration* configuration =
      window != nullptr ? window->GetWGPUConfiguration() : nullptr;
    const WGPUDevice current = configuration != nullptr ? configuration->GetDevice() : nullptr;
    const WGPUDevice made = device->second.Device;
    if (window != nullptr && current != made)
    {
      device->second.ForgetPasses();
      device = this->Devices.erase(device);
    }
    else
    {
      ++device;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::Prune()
{
  this->DropReplacedDevices();
  for (auto device = this->Devices.begin(); device != this->Devices.end();)
  {
    if (device->second.Window == nullptr)
    {
      device->second.ForgetPasses();
      device = this->Devices.erase(device);
      continue;
    }
    auto& passes = device->second.Passes;
    for (auto pass = passes.begin(); pass != passes.end();)
    {
      if (pass->second.Renderer == nullptr || pass->second.Prop == nullptr ||
        (pass->second.HasOwner && pass->second.Owner == nullptr))
      {
        ForgetDrawCall(std::get<0>(pass->first), &pass->second);
        DropFromBundle(pass->second.Renderer, pass->second.RecordedGeneration != 0);
        pass = passes.erase(pass);
      }
      else
      {
        ++pass;
      }
    }
    auto& tables = device->second.Tables;
    for (auto table = tables.begin(); table != tables.end();)
    {
      const bool used = std::any_of(passes.begin(), passes.end(),
        [&](const auto& pass) { return std::get<1>(pass.first) == table->first; });
      table = used ? std::next(table) : tables.erase(table);
    }
    ++device;
  }
  for (auto state = this->Renderers.begin(); state != this->Renderers.end();)
  {
    if (state->second.Renderer == nullptr)
    {
      state = this->Renderers.erase(state);
      continue;
    }
    auto& props = state->second.Props;
    for (auto prop = props.begin(); prop != props.end();)
    {
      prop = prop->second.Prop == nullptr ? props.erase(prop) : std::next(prop);
    }
    ++state;
  }
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::PropState&
vtkWebGPUImageResliceMapper::vtkInternals::GetPropState(vtkRenderer* renderer, vtkImageSlice* prop)
{
  RendererState& state = this->Renderers[renderer];
  state.Renderer = renderer;
  PropState& propState = state.Props[prop];
  if (propState.Prop != prop)
  {
    // Nothing is known yet, or what is known is about a prop that had this address before.
    propState = PropState();
    propState.Prop = prop;
  }
  return propState;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::SetActive(
  vtkRenderer* renderer, vtkImageSlice* prop, bool active)
{
  PropState& state = this->GetPropState(renderer, prop);
  const bool changed = state.Active != active;
  state.Active = active;
  return changed;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::SetFallbackReason(
  vtkRenderer* renderer, vtkImageSlice* prop, const std::string& reason)
{
  PropState& state = this->GetPropState(renderer, prop);
  const bool changed = state.FallbackReason != reason;
  state.FallbackReason = reason;
  return changed;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::GetActive(
  vtkRenderer* renderer, vtkImageSlice* prop) const
{
  const auto state = this->Renderers.find(renderer);
  if (state == this->Renderers.end())
  {
    return false;
  }
  const auto found = state->second.Props.find(prop);
  return found != state->second.Props.end() && found->second.Prop == prop && found->second.Active;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::AnyInactive() const
{
  for (const auto& state : this->Renderers)
  {
    for (const auto& prop : state.second.Props)
    {
      if (prop.second.Prop != nullptr && !prop.second.Active)
      {
        return true;
      }
    }
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::ObserveRenderer(vtkRenderer* renderer)
{
  RendererState& state = this->Renderers[renderer];
  if (state.Renderer != renderer)
  {
    // Either there was no state, or it is what a renderer left behind that was destroyed and
    // whose address this one got. Its observer went with it, and so did what it had drawn.
    state = RendererState();
    state.Renderer = renderer;
  }
  if (state.ObserverTag == 0)
  {
    state.ObserverTag = renderer->AddObserver(vtkCommand::StartEvent, this->RendererObserver);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::RendererStartCallback(
  vtkObject* caller, unsigned long, void* clientData, void*)
{
  static_cast<vtkInternals*>(clientData)->OnRendererStart(vtkRenderer::SafeDownCast(caller));
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::OnRendererStart(vtkRenderer* renderer)
{
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  const auto state = this->Renderers.find(renderer);
  if (wgpuRenderer == nullptr || state == this->Renderers.end())
  {
    return;
  }
  // What follows writes to buffers, which have to be those of the device the window has now.
  this->DropReplacedDevices();
  // A render bundle replays its draw calls whether or not their mappers are called. A mapper
  // is not called when its prop is hidden or taken out of a vtkImageStack, when its input
  // becomes empty, and in other cases nothing announces. So every draw call the bundle holds is
  // switched off here, by taking its polygon away, and SyncDeviceResources() switches it on
  // again if this frame gets there. Both writes are in place before the frame is submitted.
  //
  // The renderer still says here whether its previous frame recorded the bundle anew. A draw
  // call that was not recorded with it is no longer in the bundle.
  const bool rebuilt = wgpuRenderer->GetRebuildRenderBundle();
  for (auto& device : this->Devices)
  {
    vtkWebGPURenderWindow* window = device.second.Window;
    for (auto& pass : device.second.Passes)
    {
      PassResources& resources = pass.second;
      if (std::get<0>(pass.first) != renderer || resources.RecordedGeneration == 0)
      {
        continue;
      }
      if (rebuilt && resources.RecordedFrame != state->second.Frame)
      {
        resources.RecordedGeneration = 0;
      }
      else if (window != nullptr && resources.UniformBuffer != nullptr)
      {
        const std::uint32_t nothing[4] = { 0, 0, 0, 0 };
        window->GetWGPUConfiguration()->WriteBuffer(resources.UniformBuffer,
          offsetof(Uniforms, Counts), nothing, sizeof(nothing), "ImageResliceUniforms");
        resources.HasWritten = false;
      }
    }
  }
  ++state->second.Frame;
  state->second.Calls.clear();
  state->second.Prepared.clear();
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::CountCall(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop)
{
  // The counts start again with each frame of the renderer, which its StartEvent announces.
  // That has to hold from the first call on, whichever path the frame takes.
  this->ObserveRenderer(renderer);
  RendererState& state = this->Renderers[renderer];
  bool fromRenderer = false;
  const void* owner = GetOwner(renderer, prop, nullptr, &fromRenderer);
  const auto stage = renderer->GetRenderStage();
  const int passKey = this->GetPassKey();
  if (stage == vtkWebGPURenderer::RenderStageEnum::RecordingCommands)
  {
    ++state.Calls[{ static_cast<int>(stage), nullptr, prop, passKey }];
    if (!fromRenderer)
    {
      // The owner is not known, so the call is one in the sequence of them all.
      return;
    }
  }
  ++state.Calls[{ static_cast<int>(stage), owner, prop, passKey }];
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::PassKey
vtkWebGPUImageResliceMapper::vtkInternals::GetCurrentPassKey(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop) const
{
  // A slice that several props of the renderer hold, as two vtkImageStack objects may, has a
  // draw call for each of them, told apart by the prop that calls. A count of the calls would
  // not do: a renderer may record its props more than once after preparing them once, and need
  // not visit the same props each time. With vtkWebGPUComputeOcclusionCuller it records the
  // props of the previous frame ahead of the others, and then all that are left. What a prop
  // of the renderer holds is traversed as a whole, though, so within one owner each recording
  // goes through the draw calls in the order they were prepared in.
  const int passKey = this->GetPassKey();
  bool fromRenderer = false;
  const void* owner = GetOwner(renderer, prop, nullptr, &fromRenderer);
  int occurrence = 0;
  const auto state = this->Renderers.find(renderer);
  if (state != this->Renderers.end())
  {
    const auto& calls = state->second.Calls;
    const auto stage = renderer->GetRenderStage();
    if (stage == vtkWebGPURenderer::RenderStageEnum::RecordingCommands && !fromRenderer)
    {
      // A vtkRenderPass records the props and does not say which one it renders, as
      // vtkDefaultPass would. The renderer itself prepared them, and a pass goes through them
      // in the order of the renderer, so the calls are matched to the prepared draw calls in
      // sequence. That is wrong for a pass that leaves props out.
      const auto prepared = state->second.Prepared.find({ prop, passKey });
      if (prepared != state->second.Prepared.end() && !prepared->second.empty())
      {
        const auto counted = calls.find({ static_cast<int>(stage), nullptr, prop, passKey });
        const std::size_t call = counted != calls.end() ? std::max(0, counted->second - 1) : 0;
        return prepared->second[call % prepared->second.size()];
      }
    }
    const auto counted = calls.find({ static_cast<int>(stage), owner, prop, passKey });
    occurrence = counted != calls.end() ? std::max(0, counted->second - 1) : 0;
    if (stage == vtkWebGPURenderer::RenderStageEnum::RecordingCommands)
    {
      const auto prepared =
        calls.find({ static_cast<int>(vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources),
          owner, prop, passKey });
      if (prepared != calls.end() && prepared->second > 0)
      {
        occurrence %= prepared->second;
      }
    }
  }
  return PassKey{ renderer, prop, passKey, occurrence, owner };
}

//------------------------------------------------------------------------------
int vtkWebGPUImageResliceMapper::vtkInternals::GetPassKey() const
{
  return (this->Self->MatteEnable ? 1 : 0) | (this->Self->ColorEnable ? 2 : 0) |
    (this->Self->DepthEnable ? 4 : 0);
}

//------------------------------------------------------------------------------
std::string vtkWebGPUImageResliceMapper::vtkInternals::GetFallbackReason(
  vtkRenderer* renderer, vtkImageSlice* prop)
{
  vtkWebGPUImageResliceMapper* self = this->Self;
  // The answer depends on what the mapper holds, which has to be current first.
  this->Prune();
  if (!self->UseGPUReslice)
  {
    return "UseGPUReslice is off";
  }
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  if (window == nullptr || window->GetDevice() == nullptr)
  {
    return "the render window has no WebGPU device";
  }
  vtkImageData* input = self->GetInput();
  vtkDataArray* scalars = input != nullptr ? input->GetPointData()->GetScalars() : nullptr;
  if (scalars == nullptr)
  {
    return "the input has no scalars";
  }
  if (!scalars->HasStandardMemoryLayout())
  {
    return "the scalars are not stored as an array of tuples";
  }
  const int components = scalars->GetNumberOfComponents();
  if (components < 1 || components > 4)
  {
    return "the scalars have " + vtk::to_string(components) + " components";
  }
  int dimensions[3];
  input->GetDimensions(dimensions);
  if (scalars->GetNumberOfTuples() !=
    static_cast<vtkIdType>(dimensions[0]) * dimensions[1] * dimensions[2])
  {
    return "the scalars do not match the extent of the image";
  }
  WGPULimits limits = WGPU_LIMITS_INIT;
  wgpuDeviceGetLimits(window->GetDevice(), &limits);
  for (int i = 0; i < 3; ++i)
  {
    // vtkImageSlice does not call the mapper for an empty image, but a caller may.
    if (dimensions[i] < 1)
    {
      return "the image is empty";
    }
    if (static_cast<std::uint32_t>(dimensions[i]) > limits.maxTextureDimension3D)
    {
      return "the image is larger than the 3D texture limit of the device, " +
        vtk::to_string(limits.maxTextureDimension3D);
    }
  }
  vtkImageResliceToColors* reslice = self->ImageReslice;
  if (reslice == nullptr)
  {
    return "there is no reslice filter";
  }
  // The shader does what these classes do. What a subclass of one of them does is not known.
  if (strcmp(reslice->GetClassName(), "vtkImageResliceToColors") != 0)
  {
    return std::string("the reslice filter is a ") + reslice->GetClassName();
  }
  vtkAbstractImageInterpolator* interpolator = reslice->GetInterpolator();
  if (interpolator != nullptr && strcmp(interpolator->GetClassName(), "vtkImageInterpolator") != 0)
  {
    return std::string("the interpolator is a ") + interpolator->GetClassName();
  }
  if (interpolator != nullptr)
  {
    const int count = interpolator->GetComponentCount();
    // The border mode needs no check: vtkImageReslice sets it from its wrap and mirror options.
    if (interpolator->GetComponentOffset() != 0 || (count != -1 && count < components))
    {
      return "the interpolator selects some of the components";
    }
  }
  // Identity axes do nothing, and are what is left of the default state after the setters of the
  // direction cosines and the origin were called with it, as vtkDeserializer calls them.
  vtkMatrix4x4* axes = reslice->GetResliceAxes();
  if (reslice->GetResliceTransform() != nullptr || (axes != nullptr && !axes->IsIdentity()) ||
    reslice->GetWrap() || reslice->GetMirror() || reslice->GetStencil() != nullptr)
  {
    return "the reslice filter has a transform, reslice axes, a stencil, or wraps or mirrors";
  }
  if (reslice->GetScalarShift() != 0.0)
  {
    return "the reslice filter shifts the scalars";
  }
  // With the window and level left to the slice mapper, the filter hands over the values it
  // interpolated, as floats. SetBypass() only says so when it is switched on, so another type
  // set afterwards stays, and rounds the values before they are mapped to colors.
  if (reslice->GetBypass() && reslice->GetOutputScalarType() != VTK_FLOAT)
  {
    return "the reslice filter converts its output to another scalar type";
  }
  // Settings the superclass leaves alone, and that move or resize what the filter makes.
  if (reslice->GetOutputDimensionality() != 3 || reslice->GetInformationInput() != nullptr ||
    reslice->GetAutoCropOutput())
  {
    return "the reslice filter has an output dimensionality other than 3, an information "
           "input, or crops its output";
  }
  if (reslice->GetOutputFormat() != VTK_RGBA)
  {
    return "the reslice filter does not make RGBA colors";
  }
  // The shader composites a bounded number of samples. Taking fewer than the CPU does would
  // leave out the ends of the slab.
  if (reslice->GetSlabNumberOfSlices() > static_cast<int>(MaxSlabSamples))
  {
    return "the slab takes " + vtk::to_string(reslice->GetSlabNumberOfSlices()) +
      " samples, more than the " + vtk::to_string(MaxSlabSamples) + " the shader composites";
  }
  // With streaming the texture holds the part of the image that one slice needs.
  if (self->Streaming)
  {
    const auto device = this->Devices.find(window);
    if (device != this->Devices.end())
    {
      for (const auto& pass : device->second.Passes)
      {
        if ((pass.second.Renderer != renderer || pass.second.Prop != prop) &&
          this->IsDrawn(pass.second))
        {
          return "Streaming is on and the mapper is shared by several props or renderers";
        }
      }
    }
  }

  vtkImageProperty* property = prop->GetProperty();
  vtkScalarsToColors* table = property != nullptr ? property->GetLookupTable() : nullptr;
  std::uint32_t tableSize = 1;
  bool interpolated = false;
  if (table != nullptr)
  {
    if (table->GetIndexedLookup())
    {
      return "the lookup table uses indexed lookup";
    }
    auto* lookupTable = vtkLookupTable::SafeDownCast(table);
    auto* transferFunction = vtkColorTransferFunction::SafeDownCast(table);
    if ((lookupTable != nullptr && lookupTable->GetScale() != VTK_SCALE_LINEAR) ||
      (transferFunction != nullptr && transferFunction->GetScale() != VTK_CTF_LINEAR))
    {
      return "the lookup table uses a logarithmic scale";
    }
    std::string reason;
    tableSize = ChooseTableSize(table, limits.maxTextureDimension2D, interpolated, reason);
    if (!reason.empty())
    {
      return reason;
    }
  }
  if (!FloatsSuffice(property, table, scalars, reslice->GetScalarScale(), tableSize, interpolated))
  {
    return "the shader computes in 32 bit floats, which do not resolve values this large "
           "within this window";
  }
  return {};
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::FloatsSuffice(vtkImageProperty* property,
  vtkScalarsToColors* table, vtkDataArray* scalars, double scalarScale, std::uint32_t tableSize,
  bool interpolated)
{
  // The window, as the range FillUniforms() maps the values from, and the number of steps the
  // output takes across it: levels of gray, entries of a table of bins, or for a table that is
  // interpolated, levels of gray within each of its entries.
  const int components = scalars->GetNumberOfComponents();
  const double window = property != nullptr ? property->GetColorWindow() : 255.0;
  const double level = property != nullptr ? property->GetColorLevel() : 127.5;
  double range[2] = { level - 0.5 * window, level + 0.5 * window };
  double steps = 255.0;
  bool magnitude = false;
  if (table != nullptr)
  {
    // A color transfer function keeps its range whatever it is given.
    if (property->GetUseLookupTableScalarRange() ||
      vtkColorTransferFunction::SafeDownCast(table) != nullptr)
    {
      std::copy_n(table->GetRange(), 2, range);
    }
    int vectorMode = components == 1 ? vtkScalarsToColors::COMPONENT : table->GetVectorMode();
    if (components > 1 && vectorMode == vtkScalarsToColors::MAGNITUDE &&
      table->GetVectorSize() == 1)
    {
      vectorMode = vtkScalarsToColors::COMPONENT;
    }
    if (vectorMode == vtkScalarsToColors::COMPONENT || vectorMode == vtkScalarsToColors::MAGNITUDE)
    {
      magnitude = vectorMode == vtkScalarsToColors::MAGNITUDE;
      steps = interpolated ? 255.0 * std::max<std::uint32_t>(1, tableSize - 1) : tableSize;
    }
  }

  // The largest magnitude the shader handles: that of the values, which the range of the
  // scalars bounds, and that of the window. The range is cached by the array.
  double largest = std::max(std::abs(range[0]), std::abs(range[1]));
  for (int c = magnitude ? -1 : 0; c < (magnitude ? 0 : components); ++c)
  {
    double values[2];
    scalars->GetFiniteRange(values, c);
    if (values[0] <= values[1])
    {
      largest = std::max(
        largest, std::max(std::abs(values[0]), std::abs(values[1])) * std::abs(scalarScale));
    }
  }

  // A 32 bit float carries 24 bits, so it holds a magnitude to one part in 2^24. That keeps the
  // colors within a step of what the CPU computes in doubles while the largest magnitude, in
  // steps of the output, fits in those bits. It takes 16 bit values under a window one unit wide.
  // A window of zero is a threshold, whose step is one unit of the values.
  constexpr double FloatResolution = 16777216.0;
  const double width = std::abs(range[1] - range[0]);
  return width > 0.0 ? largest * steps <= FloatResolution * width : largest <= FloatResolution;
}

//------------------------------------------------------------------------------
std::uint32_t vtkWebGPUImageResliceMapper::vtkInternals::ChooseTableSize(
  vtkScalarsToColors* table, std::uint32_t maximumWidth, bool& interpolated, std::string& reason)
{
  interpolated = false;
  if (table == nullptr)
  {
    return 1;
  }
  if (maximumWidth <= TableExtraTexels + 1)
  {
    reason = "the device has no room for a lookup table";
    return 0;
  }
  const std::uint32_t maximumEntries = maximumWidth - TableExtraTexels;

  auto* lookupTable = vtkLookupTable::SafeDownCast(table);
  if (lookupTable != nullptr && strcmp(table->GetClassName(), "vtkLookupTable") != 0 &&
    strcmp(table->GetClassName(), "vtkWindowLevelLookupTable") != 0)
  {
    // A subclass may map a scalar by more than its value.
    reason = std::string("the lookup table is a ") + table->GetClassName();
    return 0;
  }
  if (lookupTable != nullptr)
  {
    // One texel per table value reproduces the table exactly.
    const vtkIdType entries = std::max<vtkIdType>(1, lookupTable->GetNumberOfTableValues());
    if (entries > static_cast<vtkIdType>(maximumEntries))
    {
      reason = "the lookup table has more entries than a texture of the device is wide";
      return 0;
    }
    return static_cast<std::uint32_t>(entries);
  }

  auto* transferFunction = vtkColorTransferFunction::SafeDownCast(table);
  if (transferFunction == nullptr || strcmp(table->GetClassName(), "vtkColorTransferFunction") != 0)
  {
    // What another class does with a scalar is not known here.
    reason = std::string("the lookup table is a ") + table->GetClassName();
    return 0;
  }
  // A function made of straight segments in RGB is the same as its samples at the nodes with
  // linear interpolation between them. A texture can hold that when the nodes lie on a regular
  // grid, which is searched for here, coarsest first.
  if (transferFunction->GetColorSpace() != VTK_CTF_RGB)
  {
    reason = "the color transfer function does not interpolate in RGB";
    return 0;
  }
  const int nodes = transferFunction->GetSize();
  std::vector<double> positions;
  for (int i = 0; i < nodes; ++i)
  {
    double node[6];
    transferFunction->GetNodeValue(i, node);
    if (node[4] != 0.5 || node[5] != 0.0)
    {
      reason = "the color transfer function has a midpoint or a sharpness";
      return 0;
    }
    if (!positions.empty() && node[0] <= positions.back())
    {
      reason = "the color transfer function has two nodes at one value";
      return 0;
    }
    positions.push_back(node[0]);
  }
  interpolated = true;
  if (nodes < 2)
  {
    return 2;
  }
  const double length = positions.back() - positions.front();
  for (std::uint32_t steps = static_cast<std::uint32_t>(nodes - 1); steps < maximumEntries; ++steps)
  {
    // Every node needs a grid point of its own.
    bool onGrid = true;
    double previous = 0.0;
    for (int i = 1; i < nodes && onGrid; ++i)
    {
      const double step = (positions[i] - positions.front()) / length * steps;
      onGrid = std::abs(step - std::round(step)) <= 1e-6 && std::round(step) > previous;
      previous = std::round(step);
    }
    if (onGrid)
    {
      return steps + 1;
    }
  }
  reason = "the nodes of the color transfer function do not lie on a grid that fits a texture";
  return 0;
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::VolumeFormat
vtkWebGPUImageResliceMapper::vtkInternals::ChooseVolumeFormat(int scalarType, int components)
{
  VolumeFormat format;
  // There are no three component formats.
  format.TextureComponents = components == 3 ? 4 : components;
  switch (scalarType)
  {
    case VTK_UNSIGNED_CHAR:
      format.Kind = SampleKind::UnsignedInteger;
      format.BytesPerComponent = 1;
      break;
    case VTK_SIGNED_CHAR:
      format.Kind = SampleKind::SignedInteger;
      format.BytesPerComponent = 1;
      break;
    case VTK_CHAR:
      format.Kind =
        VTK_TYPE_CHAR_IS_SIGNED ? SampleKind::SignedInteger : SampleKind::UnsignedInteger;
      format.BytesPerComponent = 1;
      break;
    case VTK_SHORT:
      format.Kind = SampleKind::SignedInteger;
      format.BytesPerComponent = 2;
      break;
    case VTK_UNSIGNED_SHORT:
      format.Kind = SampleKind::UnsignedInteger;
      format.BytesPerComponent = 2;
      break;
    case VTK_INT:
      format.Kind = SampleKind::SignedInteger;
      format.BytesPerComponent = 4;
      break;
    case VTK_UNSIGNED_INT:
      format.Kind = SampleKind::UnsignedInteger;
      format.BytesPerComponent = 4;
      break;
    case VTK_FLOAT:
      format.Kind = SampleKind::Float;
      format.BytesPerComponent = 4;
      break;
    default:
      // Doubles and 64 bit integers have no texture format.
      format.Kind = SampleKind::Float;
      format.BytesPerComponent = 4;
      format.ConvertToFloat = true;
      break;
  }

  // Indexed by the size of a component, then by the number of components.
  static const WGPUTextureFormat unsignedFormats[3][3] = {
    { WGPUTextureFormat_R8Uint, WGPUTextureFormat_RG8Uint, WGPUTextureFormat_RGBA8Uint },
    { WGPUTextureFormat_R16Uint, WGPUTextureFormat_RG16Uint, WGPUTextureFormat_RGBA16Uint },
    { WGPUTextureFormat_R32Uint, WGPUTextureFormat_RG32Uint, WGPUTextureFormat_RGBA32Uint }
  };
  static const WGPUTextureFormat signedFormats[3][3] = {
    { WGPUTextureFormat_R8Sint, WGPUTextureFormat_RG8Sint, WGPUTextureFormat_RGBA8Sint },
    { WGPUTextureFormat_R16Sint, WGPUTextureFormat_RG16Sint, WGPUTextureFormat_RGBA16Sint },
    { WGPUTextureFormat_R32Sint, WGPUTextureFormat_RG32Sint, WGPUTextureFormat_RGBA32Sint }
  };
  static const WGPUTextureFormat floatFormats[3] = { WGPUTextureFormat_R32Float,
    WGPUTextureFormat_RG32Float, WGPUTextureFormat_RGBA32Float };
  const int sizeIndex = format.BytesPerComponent == 1 ? 0 : (format.BytesPerComponent == 2 ? 1 : 2);
  const int componentIndex =
    format.TextureComponents == 1 ? 0 : (format.TextureComponents == 2 ? 1 : 2);
  switch (format.Kind)
  {
    case SampleKind::UnsignedInteger:
      format.Format = unsignedFormats[sizeIndex][componentIndex];
      break;
    case SampleKind::SignedInteger:
      format.Format = signedFormats[sizeIndex][componentIndex];
      break;
    default:
      format.Format = floatFormats[componentIndex];
      break;
  }
  return format;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::UpdateVolumeTexture(
  vtkWebGPURenderWindow* window, const void* renderer, std::uint64_t frame, vtkImageData* input,
  vtkDataArray* scalars, const int* largest)
{
  int dimensions[3];
  input->GetDimensions(dimensions);
  const int components = scalars->GetNumberOfComponents();
  const VolumeFormat format = ChooseVolumeFormat(scalars->GetDataType(), components);
  const vtkMTimeType dataTime = std::max(scalars->GetMTime(), input->GetMTime());

  // With Streaming the part of the image a slice needs changes its size as the slice moves, by
  // a voxel or so at a time. A texture with some room to spare is made for it, and taken again
  // as long as the part fits, without holding much more than the part. Otherwise the texture
  // has the size of the image.
  int allocation[3];
  std::copy_n(dimensions, 3, allocation);
  vtkTypeInt64 allocated = 1;
  vtkTypeInt64 needed = 1;
  bool fits = true;
  for (int i = 0; i < 3; ++i)
  {
    if (largest != nullptr)
    {
      allocation[i] = std::max(
        dimensions[i], std::min(largest[i], dimensions[i] + std::max(16, dimensions[i] / 8)));
    }
    fits = fits &&
      (largest != nullptr ? dimensions[i] <= this->TextureDimensions[i]
                          : dimensions[i] == this->TextureDimensions[i]);
    allocated *= this->TextureDimensions[i];
    needed *= allocation[i];
  }
  const bool sameTexture = this->VolumeTexture != nullptr && this->Format.Format == format.Format &&
    fits && allocated <= 2 * needed;
  if (sameTexture && this->UploadedScalars == scalars && this->UploadTime >= dataTime &&
    std::equal(dimensions, dimensions + 3, this->VolumeDimensions))
  {
    return true;
  }

  // A write into a texture is carried out at once, and the draw calls of a frame only when the
  // window submits it. A renderer that drew earlier in this frame has encoded a draw call that
  // reads the texture, and would show what is written now. So the new contents get a texture of
  // their own then, and the earlier draw call keeps the one it was prepared with.
  auto* configuration = window->GetWGPUConfiguration();
  if (!sameTexture || this->VolumeReadFor == this->EncoderCount)
  {
    const bool refusedBefore = this->RefusedFormat == format.Format &&
      std::equal(allocation, allocation + 3, this->RefusedDimensions);
    if (refusedBefore && this->RefusalConfirmed)
    {
      // The device has no room for this texture. Asking again every frame would not help.
      return false;
    }
    // Creating a texture that the device cannot allocate gives an object all the same, and an
    // error that is reported later. Both kinds of error are collected and looked at before the
    // texture is kept.
    wgpuDevicePushErrorScope(configuration->GetDevice(), WGPUErrorFilter_OutOfMemory);
    wgpuDevicePushErrorScope(configuration->GetDevice(), WGPUErrorFilter_Validation);
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "ImageResliceVolume", WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_3D;
    descriptor.size = { static_cast<std::uint32_t>(allocation[0]),
      static_cast<std::uint32_t>(allocation[1]), static_cast<std::uint32_t>(allocation[2]) };
    descriptor.format = format.Format;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    // The texture this one replaces goes first, so that the two need not fit side by side.
    // The bind groups hold its view, and so does every render bundle that recorded one of
    // them, in whichever renderer. The texture is released, not destroyed: a draw call that
    // another renderer encoded earlier in this frame may name it, and a frame that names a
    // destroyed texture is refused as a whole.
    for (auto& pass : this->Passes)
    {
      pass.second.BindGroup = nullptr;
      DropFromBundle(pass.second.Renderer, pass.second.RecordedGeneration != 0);
    }
    this->UploadedScalars = nullptr;
    this->VolumeView = nullptr;
    this->VolumeTexture = nullptr;
    this->VolumeReadFor = 0;
    this->VolumeTexture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_3D;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = 1;
    if (this->VolumeTexture != nullptr)
    {
      this->VolumeView = vtkWebGPU::TextureView::Acquire(
        configuration->CreateView(this->VolumeTexture, viewDescriptor));
    }
    const bool created = PopErrorScopes(configuration, 2);
    if (!created || this->VolumeTexture == nullptr || this->VolumeView == nullptr)
    {
      this->VolumeView = nullptr;
      this->VolumeTexture = nullptr;
      // Draw calls encoded earlier in the frame keep the previous texture alive until the
      // frame is submitted, and this one then had to fit beside it. So a refusal only counts
      // once a renderer has met it in two of its frames.
      if (!refusedBefore)
      {
        this->RefusedFormat = format.Format;
        std::copy(allocation, allocation + 3, this->RefusedDimensions);
        this->RefusedIn.clear();
        this->RefusalConfirmed = false;
      }
      const auto first = this->RefusedIn.find(renderer);
      if (first == this->RefusedIn.end())
      {
        this->RefusedIn[renderer] = frame;
      }
      else if (first->second != frame)
      {
        this->RefusalConfirmed = true;
      }
      return false;
    }
    this->RefusedFormat = WGPUTextureFormat_Undefined;
    this->RefusedIn.clear();
    this->RefusalConfirmed = false;
    this->Format = format;
    std::copy(allocation, allocation + 3, this->TextureDimensions);
  }
  this->VolumeComponents = components;

  vtkSmartPointer<vtkFloatArray> converted;
  const unsigned char* source = static_cast<const unsigned char*>(scalars->GetVoidPointer(0));
  if (format.ConvertToFloat)
  {
    converted = vtkSmartPointer<vtkFloatArray>::New();
    converted->DeepCopy(scalars);
    source = static_cast<const unsigned char*>(converted->GetVoidPointer(0));
  }

  const std::size_t sourceVoxelBytes =
    static_cast<std::size_t>(format.BytesPerComponent) * components;
  const std::size_t textureVoxelBytes =
    static_cast<std::size_t>(format.BytesPerComponent) * format.TextureComponents;
  const std::size_t voxelsPerSlice = static_cast<std::size_t>(dimensions[0]) * dimensions[1];
  const std::size_t sliceBytes = voxelsPerSlice * textureVoxelBytes;
  const int slicesPerChunk = static_cast<int>(
    std::max<std::size_t>(1, UploadChunkBytes / std::max<std::size_t>(1, sliceBytes)));

  // Three components are padded to four.
  std::vector<unsigned char> padded;
  const bool pad = sourceVoxelBytes != textureVoxelBytes;

  auto queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(window->GetDevice()));
  for (int first = 0; first < dimensions[2]; first += slicesPerChunk)
  {
    const int count = std::min(slicesPerChunk, dimensions[2] - first);
    const std::size_t voxels = voxelsPerSlice * count;
    const unsigned char* chunk = source + voxelsPerSlice * first * sourceVoxelBytes;
    if (pad)
    {
      padded.assign(voxels * textureVoxelBytes, 0);
      for (std::size_t i = 0; i < voxels; ++i)
      {
        std::memcpy(
          padded.data() + i * textureVoxelBytes, chunk + i * sourceVoxelBytes, sourceVoxelBytes);
      }
      chunk = padded.data();
    }

    WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    destination.texture = this->VolumeTexture;
    destination.mipLevel = 0;
    destination.origin = { 0, 0, static_cast<std::uint32_t>(first) };
    destination.aspect = WGPUTextureAspect_All;

    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.offset = 0;
    layout.bytesPerRow = static_cast<std::uint32_t>(dimensions[0] * textureVoxelBytes);
    layout.rowsPerImage = static_cast<std::uint32_t>(dimensions[1]);

    const WGPUExtent3D extent = { static_cast<std::uint32_t>(dimensions[0]),
      static_cast<std::uint32_t>(dimensions[1]), static_cast<std::uint32_t>(count) };
    wgpuQueueWriteTexture(queue, &destination, chunk, voxels * textureVoxelBytes, &layout, &extent);
  }

  std::copy(dimensions, dimensions + 3, this->VolumeDimensions);
  this->UploadedScalars = scalars;
  this->UploadTime = dataTime;
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::TableResources::Update(
  vtkWebGPURenderWindow* window, vtkScalarsToColors* table, std::uint32_t size, bool interpolated,
  bool keepContents, bool& viewChanged)
{
  double range[2] = { 0.0, 1.0 };
  double alpha = 1.0;
  vtkMTimeType tableTime = 0;
  if (table != nullptr)
  {
    std::copy_n(table->GetRange(), 2, range);
    alpha = table->GetAlpha();
    tableTime = table->GetMTime();
  }

  if (this->Texture != nullptr && this->Uploaded == table && this->UploadTime >= tableTime &&
    this->Size == size && this->Interpolated == interpolated && this->Alpha == alpha &&
    this->Range[0] == range[0] && this->Range[1] == range[1])
  {
    return true;
  }

  // The values in the middle of each bin, or at regular steps from one end of the range to the
  // other, then one below the range, one above it, and NaN.
  const std::uint32_t width = size + TableExtraTexels;
  std::vector<unsigned char> colors(4 * static_cast<std::size_t>(width), 255);
  if (table != nullptr)
  {
    vtkNew<vtkDoubleArray> values;
    values->SetNumberOfComponents(1);
    values->SetNumberOfTuples(width);
    const double length = range[1] - range[0];
    for (std::uint32_t i = 0; i < size; ++i)
    {
      values->SetValue(i,
        interpolated ? range[0] + i * length / std::max<std::uint32_t>(1, size - 1)
                     : range[0] + (i + 0.5) * length / size);
    }
    const double margin = length > 0.0 ? length : 1.0;
    values->SetValue(size, range[0] - margin);
    values->SetValue(size + 1, range[1] + margin);
    values->SetValue(size + 2, vtkMath::Nan());
    table->MapScalarsThroughTable(values, colors.data(), VTK_RGBA);
  }

  // The range of a vtkLookupTable decides where its entries are read, which the uniforms say,
  // and not what they are. So when the range is all that changed, as when the images of a
  // vtkImageStack share the table under different windows and levels and each sets its own
  // range, the texture stays. Replacing it would also take the bind groups of the passes of
  // this prop that were prepared earlier in the frame.
  const bool sameColors =
    this->Texture != nullptr && this->Width == width && colors == this->Colors;
  if (!sameColors)
  {
    if (!this->Upload(window, colors, width, keepContents, viewChanged))
    {
      return false;
    }
  }

  this->Uploaded = table;
  this->UploadTime = tableTime;
  this->Size = size;
  this->Interpolated = interpolated;
  this->Alpha = alpha;
  this->Range[0] = range[0];
  this->Range[1] = range[1];
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::TableResources::Upload(
  vtkWebGPURenderWindow* window, std::vector<unsigned char>& colors, std::uint32_t width,
  bool keepContents, bool& viewChanged)
{
  // A texture that a draw call of this frame already reads is left as it is. See
  // DeviceResources::UpdateVolumeTexture().
  auto* configuration = window->GetWGPUConfiguration();
  if (this->Texture == nullptr || this->Width != width || keepContents)
  {
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "ImageResliceColorTable", WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.size = { width, 1, 1 };
    descriptor.format = WGPUTextureFormat_RGBA8Unorm;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    this->Texture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));
    this->ReadFor = 0;
    viewChanged = true;
    if (this->Texture == nullptr)
    {
      this->View = nullptr;
      return false;
    }

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2D;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = 1;
    this->View =
      vtkWebGPU::TextureView::Acquire(configuration->CreateView(this->Texture, viewDescriptor));
    this->Width = width;
  }

  WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  destination.texture = this->Texture;
  destination.mipLevel = 0;
  destination.origin = { 0, 0, 0 };
  destination.aspect = WGPUTextureAspect_All;
  WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
  layout.offset = 0;
  layout.bytesPerRow = 4 * width;
  layout.rowsPerImage = 1;
  const WGPUExtent3D extent = { width, 1, 1 };
  auto queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(window->GetDevice()));
  wgpuQueueWriteTexture(queue, &destination, colors.data(), colors.size(), &layout, &extent);
  this->Colors = std::move(colors);
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::EnsureBindGroupLayout(
  vtkWebGPURenderWindow* window)
{
  WGPUTextureSampleType sampleType = WGPUTextureSampleType_UnfilterableFloat;
  if (this->Format.Kind == SampleKind::SignedInteger)
  {
    sampleType = WGPUTextureSampleType_Sint;
  }
  else if (this->Format.Kind == SampleKind::UnsignedInteger)
  {
    sampleType = WGPUTextureSampleType_Uint;
  }
  const int kind = static_cast<int>(this->Format.Kind);
  if (this->BindGroupLayout != nullptr && this->LayoutSampleKind == kind)
  {
    return true;
  }

  std::vector<WGPUBindGroupLayoutEntry> entries(3, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT);
  entries[0].binding = 0;
  entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
  entries[0].buffer.type = WGPUBufferBindingType_Uniform;
  entries[0].buffer.minBindingSize = sizeof(Uniforms);

  entries[1].binding = 1;
  entries[1].visibility = WGPUShaderStage_Fragment;
  entries[1].texture.sampleType = sampleType;
  entries[1].texture.viewDimension = WGPUTextureViewDimension_3D;

  // The table is read a texel at a time, never filtered.
  entries[2].binding = 2;
  entries[2].visibility = WGPUShaderStage_Fragment;
  entries[2].texture.sampleType = WGPUTextureSampleType_Float;
  entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;

  WGPUBindGroupLayoutDescriptor descriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "ImageResliceBindGroupLayout", WGPU_STRLEN };
  descriptor.entryCount = entries.size();
  descriptor.entries = entries.data();
  this->BindGroupLayout = vtkWebGPU::BindGroupLayout::Acquire(
    wgpuDeviceCreateBindGroupLayout(window->GetDevice(), &descriptor));
  this->LayoutSampleKind = kind;
  // Everything made with the previous layout goes with it.
  this->Pipelines.clear();
  for (auto& pass : this->Passes)
  {
    pass.second.BindGroup = nullptr;
  }
  return this->BindGroupLayout != nullptr;
}

//------------------------------------------------------------------------------
WGPURenderPipeline vtkWebGPUImageResliceMapper::vtkInternals::DeviceResources::EnsurePipeline(
  vtkWebGPURenderWindow* window, vtkWebGPURenderer* renderer, bool colorWrite, bool depthWrite,
  bool idsWrite)
{
  const int kind = static_cast<int>(this->Format.Kind);
  const WGPUTextureFormat colorFormat = renderer->GetColorTextureFormat();
  const WGPUTextureFormat depthFormat = window->GetDepthStencilFormat();
  const PipelineKey key{ kind, static_cast<int>(colorFormat), static_cast<int>(depthFormat),
    colorWrite, depthWrite, idsWrite };
  const auto found = this->Pipelines.find(key);
  if (found != this->Pipelines.end())
  {
    return found->second;
  }

  WGPUDevice device = window->GetDevice();
  auto& shaderModule = this->ShaderModules[kind];
  if (shaderModule == nullptr)
  {
    std::string source = ImageResliceMapper;
    const std::string marker = "VTK_VOLUME_SAMPLE_TYPE";
    for (auto position = source.find(marker); position != std::string::npos;
         position = source.find(marker, position))
    {
      source.replace(position, marker.size(), ShaderTypeOf(kind));
    }
    source = window->PreprocessShaderSource(source);

    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = vtkWebGPUMakeStringView(source);
    WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    moduleDescriptor.label = WGPUStringView{ "ImageReslice", WGPU_STRLEN };
    moduleDescriptor.nextInChain = &wgsl.chain;
    shaderModule =
      vtkWebGPU::ShaderModule::Acquire(wgpuDeviceCreateShaderModule(device, &moduleDescriptor));
    if (shaderModule == nullptr)
    {
      return nullptr;
    }
  }

  // An image is drawn in the opaque pass and blended over what is there, as in OpenGL.
  WGPUBlendState blendState = WGPU_BLEND_STATE_INIT;
  blendState.color.srcFactor = WGPUBlendFactor_SrcAlpha;
  blendState.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blendState.color.operation = WGPUBlendOperation_Add;
  blendState.alpha.srcFactor = WGPUBlendFactor_One;
  blendState.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blendState.alpha.operation = WGPUBlendOperation_Add;

  const WGPUColorWriteMask writeMask =
    colorWrite ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;
  WGPUColorTargetState targets[2];
  targets[0] = WGPU_COLOR_TARGET_STATE_INIT;
  targets[0].format = colorFormat;
  targets[0].blend = &blendState;
  targets[0].writeMask = writeMask;
  // The ids the hardware selector reads. An id is a name, so it replaces what is there.
  targets[1] = WGPU_COLOR_TARGET_STATE_INIT;
  targets[1].format = window->GetPreferredSelectorIdsTextureFormat();
  targets[1].blend = nullptr;
  targets[1].writeMask =
    (colorWrite && idsWrite) ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;

  WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
  fragment.module = shaderModule;
  fragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  fragment.targetCount = 2;
  fragment.targets = targets;

  WGPUDepthStencilState depthStencil = WGPU_DEPTH_STENCIL_STATE_INIT;
  depthStencil.format = depthFormat;
  depthStencil.depthWriteEnabled = depthWrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
  depthStencil.depthCompare = WGPUCompareFunction_LessEqual;

  WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  layoutDescriptor.label = WGPUStringView{ "ImageReslicePipelineLayout", WGPU_STRLEN };
  layoutDescriptor.bindGroupLayoutCount = 1;
  const WGPUBindGroupLayout bindGroupLayout = this->BindGroupLayout;
  layoutDescriptor.bindGroupLayouts = &bindGroupLayout;
  auto layout =
    vtkWebGPU::PipelineLayout::Acquire(wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));

  WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "ImageReslicePipeline", WGPU_STRLEN };
  descriptor.layout = layout;
  descriptor.vertex.module = shaderModule;
  descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  descriptor.vertex.bufferCount = 0;
  descriptor.fragment = &fragment;
  descriptor.depthStencil = &depthStencil;
  descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  // The slice is seen from either side.
  descriptor.primitive.frontFace = WGPUFrontFace_CCW;
  descriptor.primitive.cullMode = WGPUCullMode_None;
  descriptor.multisample.count = 1;
  descriptor.multisample.mask = 0xFFFFFFFF;

  auto pipeline =
    vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &descriptor));
  if (pipeline == nullptr)
  {
    return nullptr;
  }
  const WGPURenderPipeline raw = pipeline.Get();
  this->Pipelines.emplace(key, std::move(pipeline));
  return raw;
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::FillUniforms(Uniforms& uniforms,
  vtkWebGPURenderer* renderer, vtkImageSlice* prop, vtkImageData* input, vtkScalarsToColors* table,
  const DeviceResources& device, const TableResources& tableResources,
  const SelectionIdentity& identity)
{
  vtkWebGPUImageResliceMapper* self = this->Self;
  vtkImageResliceToColors* reslice = self->ImageReslice;
  vtkImageProperty* property = prop->GetProperty();
  vtkCamera* camera = renderer->GetActiveCamera();
  std::memset(&uniforms, 0, sizeof(Uniforms));

  double sliceToWorld[16];
  vtkMatrix4x4::DeepCopy(sliceToWorld, self->SliceToWorldMatrix);

  // The polygon the slice cuts from the image.
  std::array<std::array<double, 3>, MaxPolygonPoints> polygon;
  vtkPoints* points = self->GetSlicePolygonPoints();
  std::uint32_t pointCount = points != nullptr
    ? std::min<std::uint32_t>(
        MaxPolygonPoints, static_cast<std::uint32_t>(points->GetNumberOfPoints()))
    : 0;
  for (std::uint32_t i = 0; i < pointCount; ++i)
  {
    points->GetPoint(i, polygon[i].data());
  }
  // When the slice misses the image there is no polygon. The superclass still fills the
  // viewport with the background color when it resamples a slice that faces the camera, so
  // give the background something to surround: a square on the slice plane at the focal point.
  if (pointCount < 3 && self->Background && self->SliceFacesCamera &&
    self->InternalResampleToScreenPixels && !self->SeparateWindowLevelOperation)
  {
    double worldToSlice[16];
    vtkMatrix4x4::Invert(sliceToWorld, worldToSlice);
    double center[4];
    camera->GetFocalPoint(center);
    center[3] = 1.0;
    vtkMatrix4x4::MultiplyPoint(worldToSlice, center, center);
    double onPlane[4];
    self->SlicePlane->GetOrigin(onPlane);
    onPlane[3] = 1.0;
    vtkMatrix4x4::MultiplyPoint(worldToSlice, onPlane, onPlane);
    const double half = std::max(camera->GetParallelScale(), camera->GetDistance());
    const double corners[4][2] = { { -half, -half }, { half, -half }, { half, half },
      { -half, half } };
    pointCount = 4;
    for (std::uint32_t i = 0; i < pointCount; ++i)
    {
      polygon[i] = { center[0] / center[3] + corners[i][0], center[1] / center[3] + corners[i][1],
        onPlane[2] / onPlane[3] };
    }
  }

  // The points are taken relative to the middle of the polygon so that 32 bit floats keep
  // their precision when the slice is far from the origin.
  double middle[3] = { 0.0, 0.0, 0.0 };
  for (std::uint32_t i = 0; i < pointCount; ++i)
  {
    middle[0] += polygon[i][0] / pointCount;
    middle[1] += polygon[i][1] / pointCount;
    middle[2] = polygon[i][2];
  }
  for (std::uint32_t i = 0; i < pointCount; ++i)
  {
    const double x = polygon[i][0] - middle[0];
    const double y = polygon[i][1] - middle[1];
    uniforms.Points[i][0] = static_cast<float>(x);
    uniforms.Points[i][1] = static_cast<float>(y);
    uniforms.Points[i][2] = static_cast<float>(x * BackgroundScale);
    uniforms.Points[i][3] = static_cast<float>(y * BackgroundScale);
  }

  // What the passes of a vtkImageStack draw, following vtkOpenGLImageSliceMapper.
  const bool matte = self->MatteEnable;
  const bool color = self->ColorEnable;
  const bool depth = self->DepthEnable;
  const bool backing = property != nullptr && property->GetBacking();
  const bool drawBacking = backing && (matte || (depth && !color));
  const bool drawImage = color || (!backing && depth);
  std::uint32_t flags = 0;
  flags |= self->Background ? FlagBackground : 0;
  flags |= drawBacking ? FlagBacking : 0;
  flags |= drawImage ? FlagImage : 0;
  flags |= tableResources.Interpolated ? FlagInterpolatedTable : 0;
  // The superclass fills the background in one of two ways. When it resamples a slice that
  // faces the camera, the reslice filter writes the background color into the image, which is
  // then as transparent as the prop. Otherwise vtkImageSliceMapper draws an opaque polygon
  // around the image.
  const bool colorsFromReslice = self->SliceFacesCamera && self->InternalResampleToScreenPixels &&
    !self->SeparateWindowLevelOperation;
  flags |= colorsFromReslice ? FlagBackgroundFromReslice : 0;
  // That is also the only case in which the superclass draws the checkerboard, which it cuts
  // out of the image the reslice filter made, see vtkImageResliceMapper::Update().
  flags |= (colorsFromReslice && property != nullptr && property->GetCheckerboard())
    ? FlagCheckerboard
    : 0;
  // The frame a hardware selector draws for itself leaves out what it cannot select: what is
  // not pickable, and the layers of a vtkImageStack other than the active one. Their depth
  // would hide what is behind them.
  const bool hiddenFromSelector = renderer->GetSelector() != nullptr && !identity.WritesIds;
  uniforms.Counts[3] = ((drawBacking || drawImage) && !hiddenFromSelector) ? pointCount : 0;

  // The slab. The step between its samples is the z spacing of the reslice output. A slab with
  // more samples than the shader takes is left to the CPU, see GetFallbackReason().
  const std::uint32_t slabSamples = static_cast<std::uint32_t>(
    std::clamp(reslice->GetSlabNumberOfSlices(), 1, static_cast<int>(MaxSlabSamples)));
  const double slabStep =
    slabSamples > 1 ? reslice->GetOutputSpacing()[2] * reslice->GetSlabSliceSpacingFraction() : 1.0;

  // Local coordinates (x, y, s, 1) to slice coordinates.
  double localToSlice[16] = { 1.0, 0.0, 0.0, middle[0], 0.0, 1.0, 0.0, middle[1], 0.0, 0.0,
    slabStep, middle[2], 0.0, 0.0, 0.0, 1.0 };

  // Slice coordinates to clip coordinates, with the matrices vtkWebGPUCamera uses.
  double worldToClip[16];
  vtkMatrix4x4::Multiply4x4(
    *camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(), 0, 1)->Element,
    *camera->GetModelViewTransformMatrix()->Element, worldToClip);
  double sliceToClip[16];
  vtkMatrix4x4::Multiply4x4(worldToClip, sliceToWorld, sliceToClip);
  double localToClip[16];
  vtkMatrix4x4::Multiply4x4(sliceToClip, localToSlice, localToClip);
  CopyTransposed(localToClip, uniforms.SliceToClip);

  // Slice coordinates to the index of a texel. The reslice matrix goes from slice coordinates
  // to the coordinates of the image data, and the first voxel of the extent is texel zero.
  int extent[6];
  input->GetExtent(extent);
  double dataToIndex[16];
  vtkImageData::ComputePhysicalToIndexMatrix(
    self->DataOrigin, self->DataSpacing, self->DataDirection, dataToIndex);
  dataToIndex[3] -= extent[0];
  dataToIndex[7] -= extent[2];
  dataToIndex[11] -= extent[4];
  double sliceToData[16];
  vtkMatrix4x4::DeepCopy(sliceToData, self->ResliceMatrix);
  double sliceToIndex[16];
  vtkMatrix4x4::Multiply4x4(dataToIndex, sliceToData, sliceToIndex);
  double localToIndex[16];
  vtkMatrix4x4::Multiply4x4(sliceToIndex, localToSlice, localToIndex);
  CopyTransposed(localToIndex, uniforms.SliceToIndex);

  // The bounds vtkAbstractImageInterpolator checks a sample against. They are those of the
  // whole image: with Streaming on, the input only holds the part of it that the slice needs,
  // and a sample outside of that part but inside the image reads the nearest voxel it has.
  const int* wholeExtent = self->DataWholeExtent;
  double tolerance = reslice->GetBorder() ? reslice->GetBorderThickness() : 0.0;
  tolerance = std::max(tolerance, FloorTolerance);
  for (int i = 0; i < 3; ++i)
  {
    double axisTolerance = tolerance;
    if (wholeExtent[2 * i] == wholeExtent[2 * i + 1])
    {
      axisTolerance = std::max(axisTolerance, 0.5 + FloorTolerance);
    }
    uniforms.BoundsMin[i] = static_cast<float>(wholeExtent[2 * i] - extent[2 * i] - axisTolerance);
    uniforms.BoundsMax[i] =
      static_cast<float>(wholeExtent[2 * i + 1] - extent[2 * i] + axisTolerance);
  }

  // The colors.
  double window = 255.0;
  double level = 127.5;
  double opacity = 1.0;
  double ambient = 1.0;
  double diffuse = 0.0;
  if (property != nullptr)
  {
    window = property->GetColorWindow();
    level = property->GetColorLevel();
    opacity = property->GetOpacity();
    ambient = property->GetAmbient();
    diffuse = property->GetDiffuse();
  }
  const int components = device.VolumeComponents;
  double shiftScaleRange[2] = { level - 0.5 * window, level + 0.5 * window };
  std::uint32_t colorComponents = static_cast<std::uint32_t>(components);
  std::uint32_t colorMode = ColorShiftScale;
  std::uint32_t vectorComponent = 0;
  double directAlpha = 1.0;
  if (table != nullptr)
  {
    // What vtkScalarsToColors::MapVectorsThroughTable does with its default arguments.
    int vectorMode = components == 1 ? vtkScalarsToColors::COMPONENT : table->GetVectorMode();
    int vectorSize = table->GetVectorSize();
    vectorSize = vectorSize <= 0 ? components : std::min(vectorSize, components);
    if (components > 1 && vectorMode == vtkScalarsToColors::MAGNITUDE && vectorSize == 1)
    {
      vectorMode = vtkScalarsToColors::COMPONENT;
    }
    else if (components > 1 && vectorMode == vtkScalarsToColors::COMPONENT)
    {
      vectorComponent =
        static_cast<std::uint32_t>(std::clamp(table->GetVectorComponent(), 0, components - 1));
    }
    switch (vectorMode)
    {
      case vtkScalarsToColors::COMPONENT:
        colorMode = ColorTableComponent;
        break;
      case vtkScalarsToColors::MAGNITUDE:
        colorMode = ColorTableMagnitude;
        vectorComponent = static_cast<std::uint32_t>(vectorSize);
        break;
      default:
        // The components are colors already, scaled by the range of the table.
        colorMode = ColorShiftScale;
        colorComponents = static_cast<std::uint32_t>(vectorSize);
        std::copy_n(table->GetRange(), 2, shiftScaleRange);
        // The table scales the alpha before it rounds the color to bytes, and the opacity of
        // the property comes after that, so the two cannot be one factor.
        directAlpha = table->GetAlpha();
        break;
    }
  }
  // vtkScalarsToColors keeps the sign of a range that descends, as a negative window makes it,
  // and sends everything to one end of a range without a width. That is what maps the colors
  // when there is a table or when the reslice filter makes them. Without a table and with the
  // window and level left to the slice mapper, vtkImageMapper3D maps them, and for a range
  // that does not ascend it draws white above the lower end of the range and black below.
  const double shiftScaleWidth = shiftScaleRange[1] - shiftScaleRange[0];
  const bool mappedBySliceMapper = table == nullptr && self->SeparateWindowLevelOperation;
  uniforms.ColorShiftScale[0] = static_cast<float>(-shiftScaleRange[0]);
  uniforms.ColorShiftScale[1] = shiftScaleWidth * shiftScaleWidth > 1e-30
    ? static_cast<float>(1.0 / shiftScaleWidth)
    : (shiftScaleWidth < 0.0 ? -1e15f : 1e15f);
  if (mappedBySliceMapper && shiftScaleWidth <= 0.0)
  {
    uniforms.ColorShiftScale[1] = 1e15f;
  }
  uniforms.ColorShiftScale[2] = static_cast<float>(-tableResources.Range[0]);
  // A table of bins has as many bins as entries, an interpolated one has a step less.
  const double tableSteps = tableResources.Interpolated
    ? std::max<std::uint32_t>(1, tableResources.Size - 1)
    : tableResources.Size;
  uniforms.ColorShiftScale[3] = tableResources.Range[0] < tableResources.Range[1]
    ? static_cast<float>(tableSteps / (tableResources.Range[1] - tableResources.Range[0]))
    : 1e32f;
  uniforms.Table[0] = tableResources.Size;
  uniforms.Table[1] = tableResources.Size;
  uniforms.Table[2] = tableResources.Size + 1;

  double background[4];
  self->GetBackgroundColor(property, background);
  std::copy(background, background + 4, uniforms.BackgroundColor);
  if (property != nullptr)
  {
    const double* backingColor = property->GetBackingColor();
    std::copy(backingColor, backingColor + 3, uniforms.BackingColor);
  }
  uniforms.BackingColor[3] = static_cast<float>(directAlpha);

  // The slice is lit as if by a headlight, which only matters when the property asks for
  // diffuse lighting.
  double normal[3] = { sliceToWorld[2], sliceToWorld[6], sliceToWorld[10] };
  vtkMath::Normalize(normal);
  double direction[3];
  camera->GetDirectionOfProjection(direction);
  const double light = ambient + diffuse * std::abs(vtkMath::Dot(normal, direction));
  uniforms.Material[0] = static_cast<float>(opacity);
  uniforms.Material[1] = static_cast<float>(light);
  uniforms.Material[2] = static_cast<float>(reslice->GetScalarScale());
  // The upper end of the range of the table. A scalar is compared with it as it is, since the
  // position in the table it is turned into is rounded.
  uniforms.Material[3] = static_cast<float>(tableResources.Range[1]);

  // The squares of the checkerboard, placed where vtkImageResliceMapper::CheckerboardImage()
  // and vtkImageMapper3D::CheckerboardRGBA() place them in the image the reslice filter makes
  // for the pixels of the screen.
  if ((flags & FlagCheckerboard) != 0)
  {
    double worldToSlice[16];
    vtkMatrix4x4::Invert(sliceToWorld, worldToSlice);
    double focalPoint[4];
    camera->GetFocalPoint(focalPoint);
    focalPoint[3] = 1.0;
    vtkMatrix4x4::MultiplyPoint(worldToSlice, focalPoint, focalPoint);
    double spacing[2];
    double offset[2];
    property->GetCheckerboardSpacing(spacing);
    property->GetCheckerboardOffset(offset);
    // The first pixel of that image, where the filter has it and in slice coordinates.
    double outputOrigin[4];
    double outputSpacing[3];
    reslice->GetOutputOrigin(outputOrigin);
    reslice->GetOutputSpacing(outputSpacing);
    outputOrigin[3] = 1.0;
    double firstPixel[4];
    self->DataToSliceMatrix->MultiplyPoint(outputOrigin, firstPixel);
    for (int i = 0; i < 2; ++i)
    {
      const double pixel = std::abs(outputSpacing[i]);
      // Squares without a size are as large as the pattern can be.
      const double size =
        spacing[i] != 0.0 ? std::abs(spacing[i]) : pixel * std::numeric_limits<int>::max();
      // The pattern starts at the focal point, so that the images of a scene share it. The
      // superclass then subtracts the origin of the output, which since the output has a
      // direction is a point in data coordinates, from that point in slice coordinates, and
      // counts in pixels of the output. A pixel on the edge of a square belongs to the square
      // before it.
      double start = offset[i] * spacing[i] + focalPoint[i] / focalPoint[3];
      start += firstPixel[i] / firstPixel[3] - outputOrigin[i];
      start += CheckerboardTolerance * pixel;
      start -= middle[i];
      // Two squares further the pattern is the same, and 32 bit floats need the small number.
      start = std::fmod(start, 2.0 * size);
      uniforms.Checkerboard[i] = static_cast<float>(size);
      uniforms.Checkerboard[2 + i] = static_cast<float>(start);
    }
  }
  else
  {
    uniforms.Checkerboard[0] = 1.0f;
    uniforms.Checkerboard[1] = 1.0f;
  }

  std::uint32_t interpolation = InterpolationNearest;
  if (property != nullptr)
  {
    switch (property->GetInterpolationType())
    {
      case VTK_LINEAR_INTERPOLATION:
        interpolation = InterpolationLinear;
        break;
      case VTK_CUBIC_INTERPOLATION:
        interpolation = InterpolationCubic;
        break;
      default:
        break;
    }
  }
  uniforms.Modes[0] = interpolation;
  uniforms.Modes[1] = static_cast<std::uint32_t>(reslice->GetSlabMode());
  uniforms.Modes[2] = slabSamples;
  uniforms.Modes[3] = flags;
  uniforms.Counts[0] = colorComponents;
  uniforms.Counts[1] = colorMode;
  uniforms.Counts[2] = vectorComponent;

  // Clipping planes, from world to local coordinates.
  std::uint32_t planeCount = 0;
  if (vtkPlaneCollection* planes = self->GetClippingPlanes())
  {
    double localToWorld[16];
    vtkMatrix4x4::Multiply4x4(sliceToWorld, localToSlice, localToWorld);
    const int available = planes->GetNumberOfItems();
    for (int i = 0; i < available && planeCount < MaxClippingPlanes; ++i)
    {
      vtkPlane* plane = planes->GetItem(i);
      double planeNormal[3];
      double planeOrigin[3];
      plane->GetNormal(planeNormal);
      plane->GetOrigin(planeOrigin);
      double coefficients[4];
      for (int column = 0; column < 4; ++column)
      {
        coefficients[column] = planeNormal[0] * localToWorld[column] +
          planeNormal[1] * localToWorld[4 + column] + planeNormal[2] * localToWorld[8 + column];
      }
      coefficients[3] -= vtkMath::Dot(planeNormal, planeOrigin);
      uniforms.ClippingPlanes[planeCount][0] = static_cast<float>(coefficients[0]);
      uniforms.ClippingPlanes[planeCount][1] = static_cast<float>(coefficients[1]);
      uniforms.ClippingPlanes[planeCount][3] = static_cast<float>(coefficients[3]);
      ++planeCount;
    }
  }
  uniforms.Table[3] = planeCount;

  uniforms.Ids[0] = identity.PropId;
  // The selector reads the cell ids of an ordinary frame, and draws a frame of its own to get
  // point ids.
  vtkHardwareSelector* selector = renderer->GetSelector();
  uniforms.Ids[1] = (selector != nullptr &&
                      selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
    ? 1
    : 0;
  // The ids travel as unsigned 32 bit integers, one more than the id, and vtkHardwareSelector
  // reads them as int. An image with more points than that, which Streaming makes possible,
  // can only be selected in its first layers along z.
  {
    const bool selectsPoints = uniforms.Ids[1] != 0;
    vtkTypeInt64 perLayer = 1;
    for (int i = 0; i < 2; ++i)
    {
      const vtkTypeInt64 axisPointCount = wholeExtent[2 * i + 1] - wholeExtent[2 * i] + 1;
      perLayer *= selectsPoints ? axisPointCount : std::max<vtkTypeInt64>(axisPointCount - 1, 1);
    }
    const vtkTypeInt64 layers =
      std::numeric_limits<int>::max() / std::max<vtkTypeInt64>(perLayer, 1);
    uniforms.Ids[2] = static_cast<std::uint32_t>(
      std::min<vtkTypeInt64>(layers, std::numeric_limits<std::uint32_t>::max()));
  }
  for (int i = 0; i < 3; ++i)
  {
    uniforms.WholeDimensions[i] =
      static_cast<std::uint32_t>(wholeExtent[2 * i + 1] - wholeExtent[2 * i] + 1);
    uniforms.TexelOffset[i] = extent[2 * i] - wholeExtent[2 * i];
    uniforms.LastTexel[i] = device.VolumeDimensions[i] - 1;
  }
}

//------------------------------------------------------------------------------
vtkProp* vtkWebGPUImageResliceMapper::vtkInternals::GetOwner(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop, vtkTypeUInt32* id, bool* fromRenderer)
{
  // The renderer says which prop of its list it is drawing. A slice that several of them hold
  // is called by each in turn.
  vtkTypeUInt32 position = renderer->GetCurrentPropId();
  vtkProp* owner = renderer->GetPropWithId(position);
  if (fromRenderer != nullptr)
  {
    *fromRenderer = Holds(owner, prop);
  }
  if (!Holds(owner, prop))
  {
    // Not called from the traversal of the renderer. Take the first prop that holds the slice.
    owner = nullptr;
    for (position = 0;
         (owner = renderer->GetPropWithId(position)) != nullptr && !Holds(owner, prop); ++position)
    {
    }
  }
  if (id != nullptr)
  {
    *id = position;
  }
  return owner;
}

//------------------------------------------------------------------------------
vtkWebGPUImageResliceMapper::vtkInternals::SelectionIdentity
vtkWebGPUImageResliceMapper::vtkInternals::GetSelectionIdentity(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop)
{
  SelectionIdentity identity;
  // The hardware selector names a prop by its position in the list the renderer draws. That
  // list holds a vtkImageStack or an assembly rather than what is inside, which answers to its
  // name.
  vtkTypeUInt32 id = 0;
  vtkProp* owner = GetOwner(renderer, prop, &id);
  if (owner == nullptr)
  {
    return identity;
  }
  auto* stack = owner != prop ? vtkImageStack::SafeDownCast(owner) : nullptr;
  identity.PropId = id + 1;
  identity.Pickable = owner->GetPickable() && prop->GetPickable();
  // A stack is picked through its active layer, whatever is drawn on top of it.
  identity.WritesIds = identity.Pickable && (stack == nullptr || stack->GetActiveImage() == prop);
  return identity;
}

//------------------------------------------------------------------------------
bool vtkWebGPUImageResliceMapper::vtkInternals::SyncDeviceResources(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop)
{
  vtkWebGPUImageResliceMapper* self = this->Self;
  auto* window = vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow());
  vtkImageData* input = self->GetInput();
  vtkDataArray* scalars = input != nullptr ? input->GetPointData()->GetScalars() : nullptr;
  if (window == nullptr || scalars == nullptr)
  {
    return false;
  }
  this->ObserveRenderer(renderer);
  DeviceResources& device = this->Devices[window];
  device.Window = window;
  if (static_cast<WGPUDevice>(device.Device) != window->GetDevice())
  {
    // Kept so that a device the window gets later can be told from this one.
    device.Device = vtkWebGPU::Device::Reference(window->GetDevice());
  }
  device.FollowCommandEncoder(window);

  // The filter of the superclass is left as it would be before it executes, so that an
  // application can update it to get the slice as an image.
  self->ImageReslice->SetInputConnection(self->GetInputConnection(0, 0));

  // The range of the table follows the window and level, which vtkImageMapper3D can only
  // arrange by changing the table.
  vtkImageProperty* property = prop->GetProperty();
  vtkScalarsToColors* table = property != nullptr ? property->GetLookupTable() : nullptr;
  if (table != nullptr)
  {
    if (!property->GetUseLookupTableScalarRange())
    {
      const double window_ = property->GetColorWindow();
      const double level = property->GetColorLevel();
      table->SetRange(level - 0.5 * window_, level + 0.5 * window_);
    }
    table->Build();
  }

  // With Streaming the texture may be larger than the part of the image it holds, up to the
  // whole image.
  WGPULimits limits = WGPU_LIMITS_INIT;
  wgpuDeviceGetLimits(window->GetDevice(), &limits);
  int largest[3];
  for (int i = 0; i < 3; ++i)
  {
    largest[i] = static_cast<int>(std::min<vtkTypeInt64>(
      vtkTypeInt64(self->DataWholeExtent[2 * i + 1]) - self->DataWholeExtent[2 * i] + 1,
      limits.maxTextureDimension3D));
  }
  if (!device.UpdateVolumeTexture(window, renderer, this->Renderers[renderer].Frame, input, scalars,
        self->Streaming ? largest : nullptr) ||
    !device.EnsureBindGroupLayout(window))
  {
    return false;
  }

  std::string reason;
  bool tableInterpolated = false;
  const std::uint32_t tableSize =
    ChooseTableSize(table, limits.maxTextureDimension2D, tableInterpolated, reason);
  TableResources& tableResources = device.Tables[prop];
  // The table belongs to the prop, which another renderer may have drawn earlier in the frame.
  const bool tableInUse = tableResources.ReadFor == device.EncoderCount;
  bool tableViewChanged = false;
  if (tableSize == 0 ||
    !tableResources.Update(
      window, table, tableSize, tableInterpolated, tableInUse, tableViewChanged))
  {
    return false;
  }
  if (tableViewChanged)
  {
    // The bind groups of this prop hold the previous view.
    for (auto& other : device.Passes)
    {
      if (std::get<1>(other.first) == prop)
      {
        other.second.BindGroup = nullptr;
      }
    }
  }

  const PassKey passKey = this->GetCurrentPassKey(renderer, prop);
  const SelectionIdentity identity = GetSelectionIdentity(renderer, prop);
  const bool colorWrite = self->ColorEnable || self->MatteEnable;
  const bool depthWrite = self->DepthEnable;
  const WGPURenderPipeline pipeline =
    device.EnsurePipeline(window, renderer, colorWrite, depthWrite, identity.WritesIds);
  if (pipeline == nullptr)
  {
    return false;
  }

  auto* configuration = window->GetWGPUConfiguration();
  PassResources& pass = device.Passes[passKey];
  pass.Renderer = renderer;
  pass.Prop = prop;
  if (pass.UniformBuffer == nullptr)
  {
    pass.UniformBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(sizeof(Uniforms),
      WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "ImageResliceUniforms"));
    pass.BindGroup = nullptr;
    pass.HasWritten = false;
    if (pass.UniformBuffer == nullptr)
    {
      return false;
    }
  }
  if (pass.BindGroup == nullptr)
  {
    std::vector<WGPUBindGroupEntry> entries(3, WGPU_BIND_GROUP_ENTRY_INIT);
    entries[0].binding = 0;
    entries[0].buffer = pass.UniformBuffer;
    entries[0].size = sizeof(Uniforms);
    entries[1].binding = 1;
    entries[1].textureView = device.VolumeView;
    entries[2].binding = 2;
    entries[2].textureView = tableResources.View;

    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "ImageResliceBindGroup", WGPU_STRLEN };
    descriptor.layout = device.BindGroupLayout;
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    pass.BindGroup =
      vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(window->GetDevice(), &descriptor));
    if (pass.BindGroup == nullptr)
    {
      return false;
    }
    ++pass.Generation;
  }
  if (pass.Pipeline != pipeline)
  {
    pass.Pipeline = pipeline;
    ++pass.Generation;
  }
  // A prop that moves between the opaque and the translucent props of the renderer is drawn at
  // another place in the frame.
  if (pass.Translucent != renderer->GetRecordingTranslucentPass())
  {
    pass.Translucent = renderer->GetRecordingTranslucentPass();
    ++pass.Generation;
  }

  Uniforms uniforms;
  this->FillUniforms(uniforms, renderer, prop, input, table, device, tableResources, identity);
  if (!pass.HasWritten || std::memcmp(&uniforms, &pass.Written, sizeof(Uniforms)) != 0)
  {
    configuration->WriteBuffer(
      pass.UniformBuffer, 0, &uniforms, sizeof(Uniforms), "ImageResliceUniforms");
    pass.Written = uniforms;
    pass.HasWritten = true;
  }
  device.MarkRead(window, prop);
  pass.PreparedFrame = this->Renderers[renderer].Frame;
  pass.Owner = GetOwner(renderer, prop);
  pass.HasOwner = pass.Owner != nullptr;
  this->Renderers[renderer].Prepared[{ prop, std::get<2>(passKey) }].push_back(passKey);

  // The bundle replays the draw calls in the order they were recorded in. Nothing tells a
  // mapper when the images around it are drawn in another order, as when the layers of a
  // vtkImageStack change. So each draw call remembers which one was prepared before it in this
  // renderer, the last one of a frame coming before the first one of the next. A draw call that
  // is no longer prepared at all was switched off by OnRendererStart().
  {
    std::lock_guard<std::mutex> lock(LastPreparedMutex);
    const void*& last = LastPrepared()[renderer];
    if (pass.Predecessor != last)
    {
      pass.Predecessor = last;
      ++pass.Generation;
    }
    last = &pass;
  }

  // A recorded bundle still draws with the pipeline and the bind group it was recorded with.
  if (renderer->GetUseRenderBundles() && pass.Generation != pass.RecordedGeneration)
  {
    renderer->InvalidateBundle();
  }
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUImageResliceMapper::vtkInternals::RecordDrawCommands(
  vtkWebGPURenderer* renderer, vtkImageSlice* prop)
{
  const auto device =
    this->Devices.find(vtkWebGPURenderWindow::SafeDownCast(renderer->GetRenderWindow()));
  if (device == this->Devices.end())
  {
    return;
  }
  // What follows encodes a draw call of the prop, or the renderer replays a bundle that holds
  // one, with the command encoder the window has now. That need not be the one the draw call
  // was prepared for.
  device->second.MarkRead(device->first, prop);
  const auto found = device->second.Passes.find(this->GetCurrentPassKey(renderer, prop));
  if (found == device->second.Passes.end())
  {
    return;
  }
  PassResources& pass = found->second;
  if (pass.Pipeline == nullptr || pass.BindGroup == nullptr)
  {
    return;
  }

  // The mapper has a bind group of its own in place of the one of the scene, which the props
  // drawn after it expect to find again.
  if (renderer->GetUseRenderBundles())
  {
    WGPURenderBundleEncoder encoder = renderer->GetRenderBundleEncoder();
    if (!renderer->GetRebuildRenderBundle() || encoder == nullptr)
    {
      // The bundle of the renderer already holds this draw call.
      return;
    }
    wgpuRenderBundleEncoderSetPipeline(encoder, pass.Pipeline);
    wgpuRenderBundleEncoderSetBindGroup(encoder, 0, pass.BindGroup, 0, nullptr);
    wgpuRenderBundleEncoderDraw(encoder, VertexCount, 1, 0, 0);
    wgpuRenderBundleEncoderSetBindGroup(encoder, 0, renderer->GetSceneBindGroup(), 0, nullptr);
    pass.RecordedGeneration = pass.Generation;
    const auto state = this->Renderers.find(renderer);
    pass.RecordedFrame = state != this->Renderers.end() ? state->second.Frame : 0;
  }
  else
  {
    WGPURenderPassEncoder encoder = renderer->GetRenderPassEncoder();
    wgpuRenderPassEncoderSetPipeline(encoder, pass.Pipeline);
    wgpuRenderPassEncoderSetBindGroup(encoder, 0, pass.BindGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(encoder, VertexCount, 1, 0, 0);
    wgpuRenderPassEncoderSetBindGroup(encoder, 0, renderer->GetSceneBindGroup(), 0, nullptr);
  }
}

VTK_ABI_NAMESPACE_END
