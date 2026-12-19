// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkWebGPUSurfaceLIC.h"

#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUShaderModuleInternals.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkRenderer.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderWindow.h"

#include <algorithm>
#include <array>
#include <map>
#include <string>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
const char* const LICSource = R"slang(
// vtkWebGPUSurfaceLIC's passes. The surface pixels are those whose ids hold a positive
// view depth (z); see vtkWebGPUSurfaceLIC.h for the ids' layout.
struct Params
{
    float4 size;       // the viewport's width, height in pixels; step in pixels; steps each way
    float4 lic;        // depth jump (relative); smallest magnitude; high-pass; clip
    float4 composite;  // floor, gain
    float4 viewport;   // the viewport's first pixel x, y in the targets (y down)
};

static const float PI = 3.14159265358979f;
static const uint BINS = 256;

[vk::binding(0, 0)] StructuredBuffer<Params> params;
[vk::binding(1, 0)] Texture2D<uint4> ids;
[vk::binding(2, 0)] Texture2D<float> inputImage;
[vk::binding(3, 0)] [format("r32f")] WTexture2D<float> outputImage;
[vk::binding(4, 0)] RWStructuredBuffer<Atomic<uint>> range;   // BINS counts, lo, hi bits
[vk::binding(5, 0)] Texture2D<float4> colorImage;
[vk::binding(6, 0)] [format("rgba8")] WTexture2D<float4> colorOut;

// The passes run over the renderer's viewport only: a thread's id is a pixel of it.
int2 extent() { return int2(params[0].size.xy); }
int2 origin() { return int2(params[0].viewport.xy); }
bool inViewport(int2 i) { return all(i >= origin()) && all(i < origin() + extent()); }
bool threadOutside(uint3 id) { return any(int2(id.xy) >= extent()); }
int2 pixelOf(uint3 id) { return origin() + int2(id.xy); }

// The pixel's field: direction x, y; magnitude; view depth. False off the surface.
bool fieldOf(int2 i, out float4 s)
{
    s = float4(0.f);
    if (!inViewport(i))
        return false;
    uint4 v = ids.Load(int3(i, 0));
    float depth = asfloat(v.z);
    if (!(depth > 1e-20f) || !(depth < 1e30f))
        return false;
    s = float4(f16tof32(v.x & 0xffffu), f16tof32(v.x >> 16), asfloat(v.y), depth);
    return true;
}

bool covered(int2 i)
{
    float4 s;
    return fieldOf(i, s);
}

// The field bilinearly at x (pixels, centres at +0.5) from surface texels only; false
// where fewer than half the weight is the surface's.
bool fieldAt(float2 x, out float4 value)
{
    float2 g = x - 0.5f;
    int2 i0 = int2(floor(g));
    float2 w = g - float2(i0);
    value = float4(0.f);
    float total = 0.f;
    for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
            float4 s;
            if (!fieldOf(i0 + int2(dx, dy), s))
                continue;
            float wt = (dx == 0 ? 1.f - w.x : w.x) * (dy == 0 ? 1.f - w.y : w.y);
            value += wt * s;
            total += wt;
        }
    if (total < 0.5f)
        return false;
    value /= total;
    float len = length(value.xy);
    value.xy = len > 0.f ? value.xy / len : float2(0.f);
    return len > 0.f;
}

float sourceAt(float2 x, bool fromNoise)
{
    int2 i = clamp(int2(floor(x)), origin(), origin() + extent() - 1);
    if (fromNoise) {
        uint4 v = ids.Load(int3(i, 0));
        return covered(i) ? asfloat(v.w) : 0.f;
    }
    return inputImage.Load(int3(i, 0));
}

void stream(float2 x0, float sign, float depth0, bool fromNoise, inout float sum,
            inout float weight)
{
    Params p = params[0];
    float h = p.size.z;
    int steps = int(p.size.w);
    float2 x = x0;
    float depth = depth0;
    float4 a;
    if (!fieldAt(x, a))
        return;
    for (int i = 1; i <= steps; ++i) {
        // RK2 (midpoint); the field at a step's end starts the next.
        float4 m, b;
        if (a.z < p.lic.y || !fieldAt(x + 0.5f * h * sign * a.xy, m))
            break;
        x += h * sign * m.xy;
        if (!fieldAt(x, b) || abs(b.w - depth) > p.lic.x * depth)
            break;
        depth = b.w;
        a = b;
        float wt = 0.5f + 0.5f * cos(PI * float(i) / float(steps + 1));
        sum += wt * sourceAt(x, fromNoise);
        weight += wt;
    }
}

void licAt(uint3 id, bool fromNoise)
{
    if (threadOutside(id))
        return;
    int2 p = pixelOf(id);
    float4 here;
    if (!fieldOf(p, here)) {
        outputImage.Store(p, 0.f);
        return;
    }
    float2 x0 = float2(p) + 0.5f;
    float sum = sourceAt(x0, fromNoise), weight = 1.f;
    stream(x0, 1.f, here.w, fromNoise, sum, weight);
    stream(x0, -1.f, here.w, fromNoise, sum, weight);
    outputImage.Store(p, sum / weight);
}

[shader("compute")] [numthreads(8, 8, 1)]
void lic_noise(uint3 id : SV_DispatchThreadID) { licAt(id, true); }

[shader("compute")] [numthreads(8, 8, 1)]
void lic_image(uint3 id : SV_DispatchThreadID) { licAt(id, false); }

[shader("compute")] [numthreads(8, 8, 1)]
void histogram(uint3 id : SV_DispatchThreadID)
{
    int2 p = pixelOf(id);
    if (threadOutside(id) || !covered(p))
        return;
    float v = saturate(inputImage.Load(int3(p, 0)));
    range[min(uint(v * float(BINS)), BINS - 1)].add(1u);
}

[shader("compute")] [numthreads(1, 1, 1)]
void percentiles(uint3 id : SV_DispatchThreadID)
{
    uint total = 0;
    for (uint i = 0; i < BINS; ++i)
        total += range[i].load();
    uint clip = uint(params[0].lic.w * float(total));
    uint below = 0, lo = 0;
    while (lo < BINS - 1 && below + range[lo].load() <= clip)
        below += range[lo++].load();
    uint above = 0, hi = BINS - 1;
    while (hi > lo && above + range[hi].load() <= clip)
        above += range[hi--].load();
    range[BINS].store(asuint(float(lo) / float(BINS)));
    range[BINS + 1].store(asuint(float(hi + 1) / float(BINS)));
}

[shader("compute")] [numthreads(8, 8, 1)]
void enhance(uint3 id : SV_DispatchThreadID)
{
    if (threadOutside(id))
        return;
    int2 p = pixelOf(id);
    if (!covered(p)) {
        outputImage.Store(p, 0.f);
        return;
    }
    float lo = asfloat(range[BINS].load()), hi = asfloat(range[BINS + 1].load());
    float scale = hi > lo ? 1.f / (hi - lo) : 0.f;
    float centre = (inputImage.Load(int3(p, 0)) - lo) * scale;
    float sum = 0.f, count = 0.f;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            int2 i = p + int2(dx, dy);
            if (!covered(i))
                continue;
            sum += (inputImage.Load(int3(i, 0)) - lo) * scale;
            count += 1.f;
        }
    float k = params[0].lic.z;
    outputImage.Store(p, saturate(centre + k * (centre - sum / max(count, 1.f))));
}

[shader("compute")] [numthreads(8, 8, 1)]
void copy_color(uint3 id : SV_DispatchThreadID)
{
    if (threadOutside(id))
        return;
    int2 p = pixelOf(id);
    colorOut.Store(p, colorImage.Load(int3(p, 0)));
}

[shader("compute")] [numthreads(8, 8, 1)]
void composite(uint3 id : SV_DispatchThreadID)
{
    int2 p = pixelOf(id);
    if (threadOutside(id) || !covered(p))
        return;
    float l = inputImage.Load(int3(p, 0));
    float4 c = colorImage.Load(int3(p, 0));
    float4 k = params[0].composite;
    colorOut.Store(p, float4(saturate(c.rgb * (k.x + k.y * l)), c.a));
}
)slang";

const char* const Entries[] = { "lic_noise", "lic_image", "histogram", "percentiles", "enhance",
  "copy_color", "composite" };

constexpr std::uint64_t RangeWords = 256 + 2;
constexpr std::uint64_t ParamsBytes = 4 * 4 * 4;
}

struct vtkWebGPUSurfaceLIC::Internals
{
  struct Pipeline
  {
    vtkWebGPU::ComputePipeline Handle;
    vtkWebGPU::BindGroupLayout Layout;
    std::vector<std::uint32_t> Used;
  };
  WGPUDevice Device = nullptr;
  std::map<std::string, Pipeline> Pipelines;
  int Width = 0, Height = 0;
  vtkWebGPU::Texture A, B, ColorCopy;
  vtkWebGPU::TextureView AView, BView, ColorCopyView;
  vtkWebGPU::Buffer Params;
  std::array<vtkWebGPU::Buffer, 2> Ranges;
  bool Failed = false;

  void Release()
  {
    this->Pipelines.clear();
    this->A = this->B = this->ColorCopy = nullptr;
    this->AView = this->BView = this->ColorCopyView = nullptr;
    this->Params = nullptr;
    this->Ranges = {};
    this->Width = this->Height = 0;
    this->Device = nullptr;
    this->Failed = false;
  }
};

vtkStandardNewMacro(vtkWebGPUSurfaceLIC);

vtkWebGPUSurfaceLIC::vtkWebGPUSurfaceLIC()
  : Internal(std::make_unique<Internals>())
{
}

vtkWebGPUSurfaceLIC::~vtkWebGPUSurfaceLIC() = default;

void vtkWebGPUSurfaceLIC::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "NumberOfSteps: " << this->NumberOfSteps << "\n";
  os << indent << "StepSize: " << this->StepSize << "\n";
  os << indent << "EnhancedLIC: " << this->EnhancedLIC << "\n";
  os << indent << "HighPass: " << this->HighPass << "\n";
  os << indent << "ContrastClip: " << this->ContrastClip << "\n";
  os << indent << "MinimumSpeed: " << this->MinimumSpeed << "\n";
  os << indent << "DepthJump: " << this->DepthJump << "\n";
  os << indent << "Floor: " << this->Floor << "\n";
  os << indent << "Gain: " << this->Gain << "\n";
}

const char* vtkWebGPUSurfaceLIC::GetSlangSource()
{
  return LICSource;
}

void vtkWebGPUSurfaceLIC::ReleaseGraphicsResources(vtkWindow*)
{
  this->Internal->Release();
}

void vtkWebGPUSurfaceLIC::Execute(vtkWebGPURenderWindow* window, vtkRenderer* renderer)
{
  auto& in = *this->Internal;
  if (!renderer)
  {
    return;
  }
  vtkWebGPUConfiguration* configuration = window ? window->GetWGPUConfiguration() : nullptr;
  WGPUDevice device = configuration ? configuration->GetDevice() : nullptr;
  WGPUTextureView idsView = window ? window->GetHardwareSelectorAttachmentView() : nullptr;
  WGPUTextureView colorView = window ? window->GetOffscreenColorAttachmentView() : nullptr;
  if (!device || !idsView || !colorView)
  {
    return;
  }
  if (device != in.Device)
  {
    in.Release();
    in.Device = device;
  }
  if (in.Failed)
  {
    return;
  }

  // The pipelines, compiled once per device.
  if (in.Pipelines.empty())
  {
    for (const char* entry : Entries)
    {
      std::string wgsl, error;
      std::vector<vtkWebGPUSlangInternals::ComputeBinding> bindings;
      if (!vtkWebGPUSlangInternals::CompileComputeSource(
            LICSource, entry, {}, {}, std::string("SurfaceLIC-") + entry, wgsl, bindings, error))
      {
        vtkErrorMacro(<< "Surface LIC pass '" << entry << "' failed to compile:\n" << error);
        in.Failed = true;
        in.Pipelines.clear();
        return;
      }
      Internals::Pipeline pipeline;
      for (const auto& binding : bindings)
      {
        pipeline.Used.push_back(binding.Index);
      }
      vtkWebGPU::ShaderModule module = vtkWebGPU::ShaderModule::Acquire(
        vtkWebGPUShaderModuleInternals::CreateFromWGSL(device, wgsl));
      WGPUComputePipelineDescriptor descriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
      const std::string entryName(entry); // the view points into it: kept alive
      descriptor.compute.entryPoint = vtkWebGPUMakeStringView(entryName);
      descriptor.compute.module = module;
      descriptor.layout = nullptr; // from the shader
      const std::string label = std::string("SurfaceLIC-") + entry;
      descriptor.label = vtkWebGPUMakeStringView(label);
      pipeline.Handle =
        vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(device, &descriptor));
      pipeline.Layout = vtkWebGPU::BindGroupLayout::Acquire(
        wgpuComputePipelineGetBindGroupLayout(pipeline.Handle, 0));
      in.Pipelines[entry] = std::move(pipeline);
    }
  }

  // The intermediate images, at the size of the attachments they read: the tile's pixels,
  // not the window's size, which a TileScale multiplies.
  int size[2];
  window->GetOffscreenColorAttachmentSize(size);
  const int width = size[0], height = size[1];
  if (width <= 0 || height <= 0)
  {
    return;
  }
  // The renderer's viewport, in the targets' pixels (y down), clipped to them.
  int viewportWidth, viewportHeight, viewportX, viewportY;
  renderer->GetTiledSizeAndOrigin(&viewportWidth, &viewportHeight, &viewportX, &viewportY);
  viewportY = height - viewportY - viewportHeight;
  const int x0 = std::max(viewportX, 0), y0 = std::max(viewportY, 0);
  const int x1 = std::min(viewportX + viewportWidth, width);
  const int y1 = std::min(viewportY + viewportHeight, height);
  if (x1 <= x0 || y1 <= y0)
  {
    return;
  }
  if (width != in.Width || height != in.Height)
  {
    auto texture = [&](WGPUTextureFormat format, const char* label)
    {
      WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
      descriptor.size = { static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
        1 };
      descriptor.format = format;
      descriptor.usage = WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding;
      descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
      return vtkWebGPU::Texture::Acquire(wgpuDeviceCreateTexture(device, &descriptor));
    };
    auto view = [](const vtkWebGPU::Texture& t)
    { return vtkWebGPU::TextureView::Acquire(wgpuTextureCreateView(t, nullptr)); };
    in.A = texture(WGPUTextureFormat_R32Float, "SurfaceLIC-A");
    in.B = texture(WGPUTextureFormat_R32Float, "SurfaceLIC-B");
    in.ColorCopy = texture(WGPUTextureFormat_RGBA8Unorm, "SurfaceLIC-Color");
    in.AView = view(in.A);
    in.BView = view(in.B);
    in.ColorCopyView = view(in.ColorCopy);
    in.Width = width;
    in.Height = height;
  }
  if (!in.Params)
  {
    in.Params = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(ParamsBytes,
      static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
      "SurfaceLIC-Params"));
    for (auto& r : in.Ranges)
    {
      r = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(RangeWords * 4,
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst), false,
        "SurfaceLIC-Range"));
    }
  }
  const float params[ParamsBytes / 4] = { static_cast<float>(x1 - x0), static_cast<float>(y1 - y0),
    static_cast<float>(this->StepSize), static_cast<float>(this->NumberOfSteps),
    static_cast<float>(this->DepthJump), static_cast<float>(this->MinimumSpeed),
    static_cast<float>(this->HighPass), static_cast<float>(this->ContrastClip),
    static_cast<float>(this->Floor), static_cast<float>(this->Gain), 0.f, 0.f,
    static_cast<float>(x0), static_cast<float>(y0), 0.f, 0.f };
  configuration->WriteBuffer(in.Params, 0, params, sizeof(params), "SurfaceLIC-Params");
  const std::vector<std::uint32_t> zeros(RangeWords, 0u);
  for (auto& r : in.Ranges)
  {
    configuration->WriteBuffer(r, 0, zeros.data(), zeros.size() * 4, "SurfaceLIC-Range");
  }

  WGPUCommandEncoderDescriptor encoderDescriptor = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  vtkWebGPU::CommandEncoder encoder =
    vtkWebGPU::CommandEncoder::Acquire(wgpuDeviceCreateCommandEncoder(device, &encoderDescriptor));
  // input, output, range, colour in, colour out
  auto dispatch = [&](const char* entry, WGPUTextureView input, WGPUTextureView output, int range,
                    WGPUTextureView colorIn, WGPUTextureView colorOut, bool one = false)
  {
    const auto& pipeline = in.Pipelines.at(entry);
    std::vector<WGPUBindGroupEntry> entries;
    for (std::uint32_t b : pipeline.Used)
    {
      WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
      e.binding = b;
      switch (b)
      {
        case 0:
          e.buffer = in.Params;
          e.size = ParamsBytes;
          break;
        case 1:
          e.textureView = idsView;
          break;
        case 2:
          e.textureView = input;
          break;
        case 3:
          e.textureView = output;
          break;
        case 4:
          e.buffer = in.Ranges[range];
          e.size = RangeWords * 4;
          break;
        case 5:
          e.textureView = colorIn;
          break;
        case 6:
          e.textureView = colorOut;
          break;
        default:
          break;
      }
      entries.push_back(e);
    }
    vtkWebGPU::BindGroup group = vtkWebGPU::BindGroup::Acquire(
      vtkWebGPUBindGroupInternals::MakeBindGroup(device, pipeline.Layout, entries, entry));
    WGPUComputePassDescriptor passDescriptor = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
    vtkWebGPU::ComputePassEncoder pass = vtkWebGPU::ComputePassEncoder::Acquire(
      wgpuCommandEncoderBeginComputePass(encoder, &passDescriptor));
    wgpuComputePassEncoderSetPipeline(pass, pipeline.Handle);
    wgpuComputePassEncoderSetBindGroup(pass, 0, group, 0, nullptr);
    if (one)
    {
      wgpuComputePassEncoderDispatchWorkgroups(pass, 1, 1, 1);
    }
    else
    {
      wgpuComputePassEncoderDispatchWorkgroups(pass, static_cast<std::uint32_t>((x1 - x0 + 7) / 8),
        static_cast<std::uint32_t>((y1 - y0 + 7) / 8), 1);
    }
    wgpuComputePassEncoderEnd(pass);
  };

  dispatch("copy_color", nullptr, nullptr, 0, colorView, in.ColorCopyView);
  // The input image is bound but unread (the noise comes from the ids): B, not the output.
  dispatch("lic_noise", in.BView, in.AView, 0, nullptr, nullptr);
  dispatch("histogram", in.AView, nullptr, 0, nullptr, nullptr);
  dispatch("percentiles", nullptr, nullptr, 0, nullptr, nullptr, true);
  dispatch("enhance", in.AView, in.BView, 0, nullptr, nullptr);
  if (this->EnhancedLIC)
  {
    dispatch("lic_image", in.BView, in.AView, 1, nullptr, nullptr);
    dispatch("histogram", in.AView, nullptr, 1, nullptr, nullptr);
    dispatch("percentiles", nullptr, nullptr, 1, nullptr, nullptr, true);
    dispatch("enhance", in.AView, in.BView, 1, nullptr, nullptr);
  }
  dispatch("composite", in.BView, nullptr, 0, in.ColorCopyView, colorView);

  vtkWebGPU::CommandBuffer commands =
    vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(encoder, nullptr));
  vtkWebGPU::Queue queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(device));
  WGPUCommandBuffer raw = commands;
  wgpuQueueSubmit(queue, 1, &raw);
}

VTK_ABI_NAMESPACE_END
