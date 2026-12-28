// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "Private/vtkWebGPUHandle.h"
#include "Private/vtkWebGPUHelpersPrivate.h"
#include "vtkActor2D.h"
#include "vtkArrayDispatch.h"
#include "vtkDataArray.h"
#include "vtkInformation.h"
#include "vtkMatrix4x4.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkProperty2D.h"
#include "vtkShaderProperty.h"
#include "vtkStringFormatter.h"
#include "vtkWebGPUCellToPrimitiveConverter.h"
#include "vtkWebGPUCommandEncoderDebugGroup.h"
#include "vtkWebGPUComputePass.h"
#include "vtkWebGPUPolyDataMapper2D.h"
#include "vtkWebGPURenderPipelineCache.h"
#include "vtkWebGPURenderTextureDeviceResource.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"

#include "vtkPolyData2DFSWGSL.h"
#include "vtkPolyData2DSlang.h"
#include "vtkPolyData2DVSWGSL.h"

#include "Private/vtkWebGPUBindGroupInternals.h"
#include "Private/vtkWebGPUBindGroupLayoutInternals.h"
#include "Private/vtkWebGPUPipelineLayoutInternals.h"
#include "Private/vtkWebGPUPolyDataMapper2DInternals.h"
#include "Private/vtkWebGPURenderPipelineDescriptorInternals.h"

#include <sstream>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
template <typename DestT>
struct WriteTypedArray
{
  std::size_t ByteOffset = 0;
  std::size_t NumberOfBytesWritten = 0;
  const vtkWebGPU::Buffer& DstBuffer;
  vtkSmartPointer<vtkWebGPUConfiguration> WGPUConfiguration;
  float Denominator = 1.0;

  template <typename SrcArrayT>
  void operator()(SrcArrayT* array, const char* description)
  {
    if (array == nullptr || this->DstBuffer.Get() == nullptr)
    {
      return;
    }
    const auto values = vtk::DataArrayValueRange(array);
    vtkNew<vtkAOSDataArrayTemplate<DestT>> data;
    for (const auto& value : values)
    {
      data->InsertNextValue(value / this->Denominator);
    }
    const std::size_t nbytes = data->GetNumberOfValues() * sizeof(DestT);
    this->WGPUConfiguration->WriteBuffer(
      this->DstBuffer.Get(), this->ByteOffset, data->GetPointer(0), nbytes, description);
    this->ByteOffset += nbytes;
    this->NumberOfBytesWritten += nbytes;
  }
};
}

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper2DInternals::vtkWebGPUPolyDataMapper2DInternals() = default;

//------------------------------------------------------------------------------
vtkWebGPUPolyDataMapper2DInternals::~vtkWebGPUPolyDataMapper2DInternals() = default;

//------------------------------------------------------------------------------
vtkWebGPU::BindGroupLayout vtkWebGPUPolyDataMapper2DInternals::CreateMeshAttributeBindGroupLayout(
  const WGPUDevice& device, const std::string& label,
  vtkWebGPURenderTextureDeviceResource* deviceTextureRc)
{
  using BGLEntryInitializer = vtkWebGPUBindGroupLayoutInternals::LayoutEntryInitializationHelper;
  std::vector<WGPUBindGroupLayoutEntry> entries;
  // Mapper2Dstate
  entries.emplace_back(BGLEntryInitializer{
    0, WGPUShaderStage_Vertex | WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
  // mesh_attributes
  entries.emplace_back(BGLEntryInitializer{
    1, WGPUShaderStage_Vertex | WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage });
  // mesh_data
  entries.emplace_back(
    BGLEntryInitializer{ 2, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage });
  if (deviceTextureRc)
  {
    // texture sampler
    WGPUBindGroupLayoutEntry samplerLayoutEntry = deviceTextureRc->MakeSamplerBindGroupLayoutEntry(
      3, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment));
    entries.push_back(samplerLayoutEntry);
    // texture data
    WGPUBindGroupLayoutEntry textureLayoutEntry =
      deviceTextureRc->MakeTextureViewBindGroupLayoutEntry(
        4, static_cast<WGPUShaderStage>(WGPUShaderStage_Fragment));
    entries.push_back(textureLayoutEntry);
  }
  return vtkWebGPU::BindGroupLayout::Acquire(
    vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device, entries, label));
}

//------------------------------------------------------------------------------
vtkWebGPU::BindGroupLayout vtkWebGPUPolyDataMapper2DInternals::CreateTopologyBindGroupLayout(
  const WGPUDevice& device, const std::string& label, bool homogeneousCellSize)
{
  if (homogeneousCellSize)
  {
    return vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        {
          // clang-format off
        // connectivity
        { 0, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage },
        // cell_id_offset
        { 2, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform },
          // clang-format on
        },
        label));
  }
  else
  {
    return vtkWebGPU::BindGroupLayout::Acquire(
      vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(device,
        {
          // clang-format off
        // connectivity
        { 0, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage },
        // cell_ids
        { 1, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage },
          // clang-format on
        },
        label));
  }
}

//------------------------------------------------------------------------------
const char* vtkWebGPUPolyDataMapper2DInternals::GetGraphicsPipelineTypeAsString(
  GraphicsPipeline2DType graphicsPipelineType)
{
  switch (graphicsPipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
      return "GFX_PIPELINE_POINTS";
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_2D_LINES:
      return "GFX_PIPELINE_LINES";
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE";
    case GFX_PIPELINE_2D_TRIANGLES:
      return "GFX_PIPELINE_2D_TRIANGLES";
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      return "GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE";
    case NUM_GFX_PIPELINE_2D_NB_TYPES:
      break;
  }
  return "";
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper2DInternals::IsPipelineForHomogeneousCellSize(
  GraphicsPipeline2DType graphicsPipelineType)
{
  bool isHomogenousCellSize = false;
  switch (graphicsPipelineType)
  {
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      isHomogenousCellSize = true;
      break;
    default:
      break;
  }
  return isHomogenousCellSize;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ApplyShaderReplacements(
  GraphicsPipeline2DType pipelineType, std::string& vss, std::string& fss,
  vtkWebGPURenderWindow* wgpuRenderWindow, vtkActor2D* actor)
{
  // Vertex and Fragment shader replacements
  this->ReplaceShaderVertexOutputDef(vss, fss);
  this->ReplaceShaderMapperBindings(vss, fss, wgpuRenderWindow, actor);

  // Vertex Shader replacements
  this->ReplaceVertexShaderConstantsDef(pipelineType, vss);
  this->ReplaceVertexShaderMapper2DStateDef(vss);
  this->ReplaceVertexShaderMeshArraysDescriptorDef(vss);
  this->ReplaceVertexShaderTopologyBindings(vss);
  this->ReplaceVertexShaderVertexInputDef(vss);
  this->ReplaceVertexShaderUtilityMethodsDef(pipelineType, vss);
  this->ReplaceVertexShaderVertexMainStart(vss);
  this->ReplaceVertexShaderVertexIdImpl(pipelineType, vss);
  this->ReplaceVertexShaderPrimitiveIdImpl(pipelineType, vss);
  this->ReplaceVertexShaderCellIdImpl(pipelineType, vss);
  this->ReplaceVertexShaderPositionImpl(pipelineType, vss);
  this->ReplaceVertexShaderPickingImpl(vss);
  this->ReplaceVertexShaderColorsImpl(vss);
  this->ReplaceVertexShaderUVsImpl(vss);
  this->ReplaceVertexShaderVertexMainEnd(vss);

  // Fragment Shader replacements
  this->ReplaceFragmentShaderFragmentOutputDef(fss);
  this->ReplaceFragmentShaderFragmentMainStart(fss);
  this->ReplaceFragmentShaderPickingImpl(fss);
  this->ReplaceFragmentShaderColorImpl(fss);
  this->ReplaceFragmentShaderFragmentMainEnd(fss);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceShaderVertexOutputDef(
  std::string& vss, std::string& fss)
{
  for (auto& shaderSource : { &vss, &fss })
  {
    vtkWebGPURenderPipelineCache::Substitute(*shaderSource, "//VTK::VertexOutput::Def",
      R"(struct VertexOutput
{
  @builtin(position) position: vec4<f32>,
  @location(0) color: vec4<f32>,
  @location(1) uv: vec2<f32>,
  @location(2) @interpolate(flat) cell_id: u32,
  @location(3) @interpolate(flat) prop_id: u32,
})",
      true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderConstantsDef(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  codeStream << "const BIT_POSITION_USE_CELL_COLOR: u32 = " << BIT_POSITION_USE_CELL_COLOR
             << "u;\n";
  codeStream << "const BIT_POSITION_USE_POINT_COLOR: u32 = " << BIT_POSITION_USE_POINT_COLOR
             << "u;\n";
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
      codeStream << R"(///
// (-1, 1) |-------------------------------|(1, 1)
//         |-                              |
//         |    -                          |
//         |        -                      |
// (-1, 0) |              -                |
//         |                   -           |
//         |                        -      |
//         |                              -|
// (-1,-1) |-------------------------------|(1, -1)
///
// this triangle strip describes a quad spanning a bi-unit domain.
const VERTEX_PARAMETRIC_COORDS = array(
  vec2f(-1, -1),
  vec2f(1, -1),
  vec2f(-1, 1),
  vec2f(1, 1),
);)";
      break;
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      codeStream << R"(///
// (0, 0.5) |-------------------------------|(1, 0.5)
//          |-                              |
//          |    -                          |
//          |        -                      |
// (0, 0)   |              -                |
//          |                   -           |
//          |                        -      |
//          |                              -|
// (0,-0.5) |-------------------------------|(1, -0.5)
///
const LINE_PARAMETRIC_COORDS = array(
  vec2(0, -0.5),
  vec2(1, -0.5),
  vec2(0, 0.5),
  vec2(1, 0.5),
);)";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Constants::Def", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderMapper2DStateDef(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Mapper2DState::Def",
    R"(struct Mapper2DState
{
  wcvc_matrix: mat4x4<f32>,
  color: vec4<f32>,
  point_size: f32,
  line_width: f32,
  flags: u32,
  prop_id: u32,
})",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderMeshArraysDescriptorDef(
  std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::MeshArraysDescriptor::Def",
    R"(struct AttributeArrayDescriptor
{
  start: u32,
  num_tuples: u32,
  num_components: u32,
}
struct MeshAttributes
{
  positions: AttributeArrayDescriptor,
  uvs: AttributeArrayDescriptor,
  colors: AttributeArrayDescriptor,
})",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceShaderMapperBindings(
  std::string& vss, std::string& fss, vtkWebGPURenderWindow* wgpuRenderWindow, vtkActor2D* actor)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Mapper::Bindings",
    R"(@group(0) @binding(0) var<storage, read> state: Mapper2DState;
@group(0) @binding(1) var<storage, read> mesh_attributes: MeshAttributes;
@group(0) @binding(2) var<storage, read> mesh_data: array<f32>;)",
    true);
  if (wgpuRenderWindow && actor)

  {
    if (auto* propertyKeys = actor->GetPropertyKeys())
    {
      if (propertyKeys->Has(vtkProp::GENERAL_TEXTURE_UNIT()))
      {
        const int textureUnit = propertyKeys->Get(vtkProp::GENERAL_TEXTURE_UNIT());
        if (auto devRc = wgpuRenderWindow->GetWGPUTextureCache()->GetRenderTexture(textureUnit))
        {
          const auto textureTypeStr =
            vtkWebGPURenderTextureDeviceResource::GetWGSLTexture2DTypeString(
              devRc->GetSampleType());
          std::ostringstream codeStream;
          // It is okay to not place the other bindings 0, 1, and 2 here again, as they are not used
          // in the fragment shader. However, we need to declare bindings 3 and 4 for the texture
          // sampler and texture data.
          codeStream << R"(@group(0) @binding(3) var texture_sampler: sampler;
@group(0) @binding(4) var texture_data: )"
                     << textureTypeStr << ";";
          vtkWebGPURenderPipelineCache::Substitute(
            fss, "//VTK::Mapper::Bindings", codeStream.str(), true);
        }
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderTopologyBindings(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Topology::Bindings",
    R"(@group(1) @binding(0) var<storage, read> connectivity: array<u32>;
@group(1) @binding(1) var<storage, read> cell_ids: array<u32>;
@group(1) @binding(2) var<uniform> cell_id_offset: u32;)",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderVertexInputDef(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexInput::Def",
    R"(struct VertexInput
{
  @builtin(instance_index) instance_id: u32,
  @builtin(vertex_index) vertex_id: u32,
})",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderUtilityMethodsDef(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  codeStream << R"(fn getUseCellColor(flags: u32) -> bool
{
  let result: u32 = (flags >> BIT_POSITION_USE_CELL_COLOR) & 0x1;
  return select(false, true, result == 1u);
}

fn getUsePointColor(flags: u32) -> bool
{
  let result: u32 = (flags >> BIT_POSITION_USE_POINT_COLOR) & 0x1;
  return select(false, true, result == 1u);
}

fn getVertexColor(point_id: u32, cell_id: u32) -> vec4f
{
  if getUsePointColor(state.flags)
  {
    // Smooth shading
    return vec4f(
      mesh_data[mesh_attributes.colors.start + 4u * point_id],
      mesh_data[mesh_attributes.colors.start + 4u * point_id + 1u],
      mesh_data[mesh_attributes.colors.start + 4u * point_id + 2u],
      mesh_data[mesh_attributes.colors.start + 4u * point_id + 3u]
    );
  }
  if getUseCellColor(state.flags)
  {
    // Flat shading
    return vec4f(
      mesh_data[mesh_attributes.colors.start + 4u * cell_id],
      mesh_data[mesh_attributes.colors.start + 4u * cell_id + 1u],
      mesh_data[mesh_attributes.colors.start + 4u * cell_id + 2u],
      mesh_data[mesh_attributes.colors.start + 4u * cell_id + 3u]
    );
  }
  return state.color;
}

fn getVertexCoordinates(point_id: u32) -> vec4f
{
  return vec4f(
    mesh_data[mesh_attributes.positions.start + 3u * point_id],
    mesh_data[mesh_attributes.positions.start + 3u * point_id + 1u],
    mesh_data[mesh_attributes.positions.start + 3u * point_id + 2u], 1.0
  );
}

fn getVertexUVs(point_id: u32) -> vec2f
{
  return vec2f(
    mesh_data[mesh_attributes.uvs.start + 2u * point_id],
    mesh_data[mesh_attributes.uvs.start + 2u * point_id + 1u]
  );
})";
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      codeStream <<
        R"(
fn getLinePointWorldCoordinate(line_segment_id: u32, parametric_id: u32, out_point_id: ptr<function, u32>) -> vec4f
{
  var width = state.line_width;
  // The point rendering algorithm is unstable for line_width < 1.0
  if width < 1.0
  {
    width = 1.0;
  }

  let local_position = LINE_PARAMETRIC_COORDS[parametric_id];
  let p0_vertex_id: u32 = 2 * line_segment_id;
  let p1_vertex_id = p0_vertex_id + 1;

  let p0_point_id: u32 = connectivity[p0_vertex_id];
  let p1_point_id: u32 = connectivity[p1_vertex_id];
  let p = select(2 * line_segment_id, 2 * line_segment_id + 1, local_position.x == 1);
  // compute point id based on the x component of the parametric coordinate.
  *out_point_id = u32(mix(f32(p0_point_id), f32(p1_point_id), local_position.x));

  let p0_vertex_wc = getVertexCoordinates(p0_point_id);
  let p1_vertex_wc = getVertexCoordinates(p1_point_id);

  // Widen the line perpendicular to its direction. A segment without a length has no direction;
  // treat it as a horizontal one.
  let segment = p1_vertex_wc.xy - p0_vertex_wc.xy;
  let segment_length = length(segment);
  var x_basis = vec2f(1.0, 0.0);
  if segment_length > 0.0
  {
    x_basis = segment / segment_length;
  }
  let y_basis = vec2f(-x_basis.y, x_basis.x);

  let vertex_wc = mix(p0_vertex_wc, p1_vertex_wc, local_position.x);
  return vec4f(vertex_wc.xy + local_position.y * width * y_basis, vertex_wc.zw);
      })";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::UtilityMethods::Def", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderVertexMainStart(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexMain::Start",
    R"(@vertex
fn main(vertex: VertexInput) -> VertexOutput
{
  var output: VertexOutput;)",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderVertexIdImpl(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  codeStream << "let pull_vertex_id: u32 =";
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      codeStream << " vertex.instance_id;";
      break;
    case GFX_PIPELINE_2D_TRIANGLES:
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      codeStream << " vertex.vertex_id;";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::VertexId::Impl", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderPrimitiveIdImpl(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  codeStream << "let primitive_id: u32 =";
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
      codeStream << " pull_vertex_id;";
      break;
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      codeStream << " pull_vertex_id >> 1u;";
      break;
    case GFX_PIPELINE_2D_TRIANGLES:
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      codeStream << " pull_vertex_id / 3u;";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::PrimitiveId::Impl", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderCellIdImpl(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  codeStream << "let cell_id: u32 =";
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_TRIANGLES:
      codeStream << " cell_ids[primitive_id];";
      break;
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      codeStream << " primitive_id + cell_id_offset;";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::CellId::Impl", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderPositionImpl(
  GraphicsPipeline2DType pipelineType, std::string& vss)
{
  std::ostringstream codeStream;
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
      codeStream << R"(// pull the point id
  let point_id = connectivity[pull_vertex_id];
  // pull the position for this vertex.
  var vertex_wc = getVertexCoordinates(point_id);
  var point_size = state.point_size;
  // The point rendering algorithm is unstable for point_size < 1.0
  if point_size < 1.0
  {
    point_size = 1.0;
  }
  let local_position = VERTEX_PARAMETRIC_COORDS[vertex.vertex_id];
  vertex_wc = vec4f(vertex_wc.xy + 0.5 * point_size * local_position, vertex_wc.zw);
  output.position = state.wcvc_matrix * vertex_wc;)";
      break;
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      codeStream << R"(let line_segment_id = vertex.instance_id;
  let parametric_id = vertex.vertex_id;
  var point_id: u32;
  let vertex_wc = getLinePointWorldCoordinate(line_segment_id, parametric_id, &point_id);
  output.position = state.wcvc_matrix * vertex_wc;)";
      break;
    case GFX_PIPELINE_2D_TRIANGLES:
    case GFX_PIPELINE_2D_TRIANGLES_HOMOGENEOUS_CELL_SIZE:
      codeStream << R"(// pull the point id
  let point_id = connectivity[pull_vertex_id];
  // pull the position for this vertex.
  let vertex_wc = getVertexCoordinates(point_id);
  output.position = state.wcvc_matrix * vertex_wc;)";
      break;
    default:
      break;
  }
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Position::Impl", codeStream.str(), true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderPickingImpl(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(vss, "//VTK::Picking::Impl",
    "output.cell_id = cell_id;\n  output.prop_id = state.prop_id;", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderColorsImpl(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::Colors::Impl", "output.color = getVertexColor(point_id, cell_id);", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderUVsImpl(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::UVs::Impl", "output.uv = getVertexUVs(point_id);", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceVertexShaderVertexMainEnd(std::string& vss)
{
  vtkWebGPURenderPipelineCache::Substitute(
    vss, "//VTK::VertexMain::End", "  return output;\n}", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceFragmentShaderFragmentOutputDef(std::string& fss)
{
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentOutput::Def",
    R"(struct FragmentOutput
{
  @location(0) color: vec4<f32>,
  @location(1) ids: vec4<u32>, // cell_id, prop_id, composite_id, process_id
})",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceFragmentShaderFragmentMainStart(std::string& fss)
{
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::FragmentMain::Start",
    R"(@fragment
fn main(input: VertexOutput) -> FragmentOutput
{
  var output: FragmentOutput;)",
    true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceFragmentShaderPickingImpl(std::string& fss)
{
  vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Picking::Impl",
    "output.ids = vec4<u32>(input.cell_id + 1u, input.prop_id + 1u, 1u, 1u);", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceFragmentShaderColorImpl(std::string& fss)
{
  if (this->ActorTextureUnit >= 0)
  {
    vtkWebGPURenderPipelineCache::Substitute(fss, "//VTK::Colors::Impl",
      R"(let texture_color = textureSample(texture_data, texture_sampler, input.uv);
  output.color = input.color * texture_color;)",
      true);
  }
  else
  {
    vtkWebGPURenderPipelineCache::Substitute(
      fss, "//VTK::Colors::Impl", "output.color = input.color;", true);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReplaceFragmentShaderFragmentMainEnd(std::string& fss)
{
  vtkWebGPURenderPipelineCache::Substitute(
    fss, "//VTK::FragmentMain::End", "  return output;\n}", true);
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::ReleaseGraphicsResources(vtkWindow* w)
{
  this->CellConverter->ReleaseGraphicsResources(w);
  this->Mapper2DStateData = {};
  this->AttributeDescriptorData = {};
  this->MeshData = {};
  for (int i = 0; i < vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES; ++i)
  {
    this->TopologyBindGroupInfos[i] = {};
  }
  this->LastColorTextureFormat = WGPUTextureFormat_Undefined;
  // invalidate bundles from all renderers that used this mapper.
  for (auto& wgpuRenderer : this->Renderers)
  {
    wgpuRenderer->InvalidateBundle();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::UpdateBuffers(
  vtkViewport* viewport, vtkActor2D* actor, vtkWebGPUPolyDataMapper2D* mapper)
{
  vtkPolyData* input = mapper->GetInput();
  if (input == nullptr)
  {
    vtkErrorWithObjectMacro(mapper, << "No input!");
    return;
  }
  mapper->GetInputAlgorithm()->Update();
  vtkIdType numPts = input->GetNumberOfPoints();
  if (numPts == 0)
  {
    vtkDebugWithObjectMacro(mapper, << "No points!");
    return;
  }
  if (mapper->LookupTable == nullptr)
  {
    mapper->CreateDefaultLookupTable();
  }

  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(viewport);
  if (!wgpuRenderer)
  {
    vtkErrorWithObjectMacro(
      mapper, << "vtkWebGPUPolyDataMapper2DInternals::UpdateBuffers: no vtkWebGPURenderer");
    return;
  }
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(viewport->GetVTKWindow());
  if (!wgpuRenderWindow)
  {
    vtkErrorWithObjectMacro(
      mapper, << "vtkWebGPUPolyDataMapper2DInternals::UpdateBuffers: no vtkWebGPURenderWindow");
    return;
  }
  auto* wgpuConfiguration = wgpuRenderWindow->GetWGPUConfiguration();
  if (!wgpuConfiguration)
  {
    vtkErrorWithObjectMacro(
      mapper, << "vtkWebGPUPolyDataMapper2DInternals::UpdateBuffers: no vtkWebGPUConfiguration");
    return;
  }
  auto* wgpuTextureCache = wgpuRenderWindow->GetWGPUTextureCache();
  if (!wgpuTextureCache)
  {
    vtkErrorWithObjectMacro(
      mapper, << "vtkWebGPUPolyDataMapper2DInternals::UpdateBuffers: no vtkWebGPUTextureCache");
    return;
  }

  if (!this->Renderers.count(wgpuRenderer))
  {
    this->Renderers.insert(wgpuRenderer);
  }

  bool recreateMeshBindGroup = false;
  if (this->Mapper2DStateData.Buffer == nullptr)
  {
    const auto label = "Mapper2DState-" + input->GetObjectDescription();
    this->Mapper2DStateData.Buffer =
      vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(sizeof(Mapper2DState),
        static_cast<WGPUBufferUsage>(WGPUBufferUsage_CopyDst | WGPUBufferUsage_Storage), false,
        label.c_str()));
    this->Mapper2DStateData.Size = sizeof(Mapper2DState);
    recreateMeshBindGroup = true;
  }
  if ((this->Mapper2DStateData.BuildTimeStamp < actor->GetProperty()->GetMTime()) ||
    (this->Mapper2DStateData.BuildTimeStamp < actor->GetPositionCoordinate()->GetMTime()) ||
    (this->Mapper2DStateData.BuildTimeStamp < viewport->GetMTime()) ||
    (this->Mapper2DStateData.BuildTimeStamp < viewport->GetVTKWindow()->GetMTime()))
  {
    // Get the position of the actor
    int size[2];
    size[0] = viewport->GetSize()[0];
    size[1] = viewport->GetSize()[1];

    double* vport = viewport->GetViewport();
    int* actorPos = actor->GetPositionCoordinate()->GetComputedViewportValue(viewport);

    // get window info
    double* tileViewPort = viewport->GetVTKWindow()->GetTileViewport();
    double visVP[4];
    visVP[0] = (vport[0] >= tileViewPort[0]) ? vport[0] : tileViewPort[0];
    visVP[1] = (vport[1] >= tileViewPort[1]) ? vport[1] : tileViewPort[1];
    visVP[2] = (vport[2] <= tileViewPort[2]) ? vport[2] : tileViewPort[2];
    visVP[3] = (vport[3] <= tileViewPort[3]) ? vport[3] : tileViewPort[3];
    if (visVP[0] >= visVP[2])
    {
      return;
    }
    if (visVP[1] >= visVP[3])
    {
      return;
    }
    size[0] = static_cast<int>(std::round(size[0] * (visVP[2] - visVP[0]) / (vport[2] - vport[0])));
    size[1] = static_cast<int>(std::round(size[1] * (visVP[3] - visVP[1]) / (vport[3] - vport[1])));

    const int* winSize = viewport->GetVTKWindow()->GetSize();

    int xoff = static_cast<int>(actorPos[0] - (visVP[0] - vport[0]) * winSize[0]);
    int yoff = static_cast<int>(actorPos[1] - (visVP[1] - vport[1]) * winSize[1]);

    // set ortho projection
    float left = -xoff;
    float right = -xoff + size[0];
    float bottom = -yoff;
    float top = -yoff + size[1];

    // it's an error when either left==right or top==bottom
    if (left == right)
    {
      right = left + 1.0;
    }
    if (bottom == top)
    {
      top = bottom + 1.0;
    }

    // compute the combined ModelView matrix and send it down to save time in the shader
    this->WCVCMatrix->Zero();
    this->WCVCMatrix->SetElement(0, 0, 2.0 / (right - left));
    this->WCVCMatrix->SetElement(1, 1, 2.0 / (top - bottom));
    this->WCVCMatrix->SetElement(0, 3, -1.0 * (right + left) / (right - left));
    this->WCVCMatrix->SetElement(1, 3, -1.0 * (top + bottom) / (top - bottom));
    this->WCVCMatrix->SetElement(2, 2, 0.0);
    this->WCVCMatrix->SetElement(
      2, 3, actor->GetProperty()->GetDisplayLocation() == VTK_FOREGROUND_LOCATION ? 0.0 : 1.0);
    this->WCVCMatrix->SetElement(3, 3, 1.0);
    // transpose and convert from double to float in one nested loop.
    for (int i = 0; i < 4; ++i)
    {
      for (int j = 0; j < 4; ++j)
      {
        // transpose because, shader will interpret it in a column-major order.
        this->State.WCVCMatrix[j][i] = this->WCVCMatrix->GetElement(i, j);
      }
    }
    std::array<double, 3> color = {};
    actor->GetProperty()->GetColor(color.data());
    std::copy(color.begin(), color.end(), this->State.Color);

    this->State.Color[3] = actor->GetProperty()->GetOpacity();

    this->State.PointSize = actor->GetProperty()->GetPointSize();

    this->State.LineWidth = actor->GetProperty()->GetLineWidth();

    this->State.Flags = (this->UseCellScalarMapping ? 1 : 0) << BIT_POSITION_USE_CELL_COLOR;
    this->State.Flags |= ((this->UsePointScalarMapping ? 1 : 0) << BIT_POSITION_USE_POINT_COLOR);
    this->State.PropId = this->PropId;
    wgpuConfiguration->WriteBuffer(this->Mapper2DStateData.Buffer.Get(), 0, &(this->State),
      sizeof(Mapper2DState), "Mapper2DState");
  }

  if (this->MeshData.BuildTimeStamp < mapper->GetMTime() ||
    this->MeshData.BuildTimeStamp < actor->GetMTime() ||
    this->MeshData.BuildTimeStamp < input->GetMTime() ||
    (mapper->TransformCoordinate &&
      (this->MeshData.BuildTimeStamp < viewport->GetMTime() ||
        this->MeshData.BuildTimeStamp < viewport->GetVTKWindow()->GetMTime())))
  {
    // update point data buffer.
    mapper->MapScalars(actor->GetProperty()->GetOpacity());
    if (mapper->Colors != nullptr && mapper->Colors->GetNumberOfValues() > 0)
    {
      this->UsePointScalarMapping = true;
    }
    this->UseCellScalarMapping = false;
    if (mapper->ScalarVisibility)
    {
      // We must figure out how the scalars should be mapped to the polydata.
      if ((mapper->ScalarMode == VTK_SCALAR_MODE_USE_CELL_DATA ||
            mapper->ScalarMode == VTK_SCALAR_MODE_USE_CELL_FIELD_DATA ||
            mapper->ScalarMode == VTK_SCALAR_MODE_USE_FIELD_DATA ||
            !input->GetPointData()->GetScalars()) &&
        mapper->ScalarMode != VTK_SCALAR_MODE_USE_POINT_FIELD_DATA && mapper->Colors)
      {
        this->UseCellScalarMapping = true;
        this->UsePointScalarMapping = false;
      }
    }
    this->State.Flags = (this->UseCellScalarMapping ? 1 : 0);
    this->State.Flags |= ((this->UsePointScalarMapping ? 1 : 0) << 1);
    this->State.PropId = this->PropId;
    wgpuConfiguration->WriteBuffer(this->Mapper2DStateData.Buffer.Get(), 0, &(this->State),
      sizeof(Mapper2DState), "Mapper2DState");
    vtkDataArray* pointPositions = input->GetPoints()->GetData();
    // Transform the points, if necessary
    if (mapper->TransformCoordinate)
    {
      if (!this->TransformedPoints)
      {
        this->TransformedPoints = vtk::TakeSmartPointer(vtkPoints::New());
      }
      this->TransformedPoints->SetNumberOfPoints(numPts);
      for (vtkIdType j = 0; j < numPts; j++)
      {
        mapper->TransformCoordinate->SetValue(pointPositions->GetTuple(j));
        if (mapper->TransformCoordinateUseDouble)
        {
          double* dtmp = mapper->TransformCoordinate->GetComputedDoubleViewportValue(viewport);
          this->TransformedPoints->SetPoint(j, dtmp[0], dtmp[1], 0.0);
        }
        else
        {
          int* itmp = mapper->TransformCoordinate->GetComputedViewportValue(viewport);
          this->TransformedPoints->SetPoint(j, itmp[0], itmp[1], 0.0);
        }
      }
      pointPositions = this->TransformedPoints->GetData();
      // Flag as modified so that we re-upload the transformed positions.
      pointPositions->Modified();
    }
    vtkDataArray* pointColors =
      this->UsePointScalarMapping ? vtkDataArray::SafeDownCast(mapper->Colors) : nullptr;
    vtkDataArray* pointUVs = input->GetPointData()->GetTCoords();
    vtkDataArray* cellColors =
      this->UseCellScalarMapping ? vtkDataArray::SafeDownCast(mapper->Colors) : nullptr;
    std::size_t requiredBufferSize = 0;
    for (auto* array : { pointPositions, pointUVs, pointColors, cellColors })
    {
      if (array != nullptr)
      {
        requiredBufferSize += sizeof(vtkTypeFloat32) * array->GetDataSize();
      }
    }
    const std::string meshAttrDescriptorLabel =
      "MeshAttributeDescriptor-" + input->GetObjectDescription();
    if (this->AttributeDescriptorData.Buffer == nullptr)
    {
      recreateMeshBindGroup = true;
      this->AttributeDescriptorData.Buffer = vtkWebGPU::Buffer::Acquire(
        wgpuConfiguration->CreateBuffer(sizeof(this->MeshArraysDescriptor),
          static_cast<WGPUBufferUsage>(WGPUBufferUsage_CopyDst | WGPUBufferUsage_Storage), false,
          meshAttrDescriptorLabel.c_str()));
      this->AttributeDescriptorData.Size = sizeof(this->MeshArraysDescriptor);
    }
    if (requiredBufferSize != this->MeshData.Size)
    {
      this->MeshData.Buffer = nullptr;
      // reset the build timestamp so that all data arrays are uploaded.
      this->MeshData.BuildTimeStamp = vtkTimeStamp();
    }

    if (this->MeshData.Buffer == nullptr)
    {
      recreateMeshBindGroup = true;
      const auto label = "MeshAttributes-" + input->GetObjectDescription();
      this->MeshData.Buffer =
        vtkWebGPU::Buffer::Acquire(wgpuConfiguration->CreateBuffer(requiredBufferSize,
          static_cast<WGPUBufferUsage>(WGPUBufferUsage_CopyDst | WGPUBufferUsage_Storage), false,
          label.c_str()));
      this->MeshData.Size = requiredBufferSize;
    }
    using DispatchT = vtkArrayDispatch::DispatchByArray<vtkArrayDispatch::AllArrays>;
    ::WriteTypedArray<vtkTypeFloat32> meshDataWriter{ 0, 0, this->MeshData.Buffer,
      wgpuConfiguration, 1. };
    // Only write data that has changed since last build.
    // Upload positions
    if (pointPositions != nullptr)
    {
      if (pointPositions->GetMTime() > this->MeshData.BuildTimeStamp)
      {
        this->MeshArraysDescriptor.Positions.Start =
          static_cast<vtkTypeUInt32>(meshDataWriter.ByteOffset / sizeof(vtkTypeFloat32));
        if (!DispatchT::Execute(pointPositions, meshDataWriter, "Positions"))
        {
          meshDataWriter(pointPositions, "Positions");
        }
        this->MeshArraysDescriptor.Positions.NumComponents =
          pointPositions->GetNumberOfComponents();
        this->MeshArraysDescriptor.Positions.NumTuples = pointPositions->GetNumberOfTuples();
      }
      else
      {
        vtkDebugWithObjectMacro(mapper, << "Skipping point positions upload");
        meshDataWriter.ByteOffset += sizeof(vtkTypeFloat32) * pointPositions->GetDataSize();
      }
    }
    // Upload point UVs
    if (pointUVs != nullptr)
    {
      if (pointUVs->GetMTime() > this->MeshData.BuildTimeStamp)
      {
        this->MeshArraysDescriptor.UVs.Start =
          static_cast<vtkTypeUInt32>(meshDataWriter.ByteOffset / sizeof(vtkTypeFloat32));
        if (!DispatchT::Execute(pointUVs, meshDataWriter, "UVs"))
        {
          meshDataWriter(pointUVs, "UVs");
        }
        this->MeshArraysDescriptor.UVs.NumComponents = pointUVs->GetNumberOfComponents();
        this->MeshArraysDescriptor.UVs.NumTuples = pointUVs->GetNumberOfTuples();
      }
      else
      {
        vtkDebugWithObjectMacro(mapper, << "Skipping point positions upload");
        meshDataWriter.ByteOffset += sizeof(vtkTypeFloat32) * pointUVs->GetDataSize();
      }
    }
    // Upload point colors
    if (this->UsePointScalarMapping && pointColors != nullptr)
    {
      if (pointColors->GetMTime() > this->MeshData.BuildTimeStamp)
      {
        meshDataWriter.Denominator = 255.0;
        this->MeshArraysDescriptor.Colors.Start =
          static_cast<vtkTypeUInt32>(meshDataWriter.ByteOffset / sizeof(vtkTypeFloat32));
        if (!DispatchT::Execute(pointColors, meshDataWriter, "PointColors"))
        {
          meshDataWriter(pointColors, "PointColors");
        }
        meshDataWriter.Denominator = 1.0;
        this->MeshArraysDescriptor.Colors.NumComponents = pointColors->GetNumberOfComponents();
        this->MeshArraysDescriptor.Colors.NumTuples = pointColors->GetNumberOfTuples();
      }
      else
      {
        vtkDebugWithObjectMacro(mapper, << "Skipping point colors upload");
        meshDataWriter.ByteOffset += sizeof(vtkTypeFloat32) * pointColors->GetDataSize();
      }
    }
    // Upload cell colors
    else if (this->UseCellScalarMapping && cellColors != nullptr)
    {
      if (cellColors->GetMTime() > this->MeshData.BuildTimeStamp)
      {
        meshDataWriter.Denominator = 255.0;
        this->MeshArraysDescriptor.Colors.Start =
          static_cast<vtkTypeUInt32>(meshDataWriter.ByteOffset / sizeof(vtkTypeFloat32));
        if (!DispatchT::Execute(cellColors, meshDataWriter, "CellColors"))
        {
          meshDataWriter(cellColors, "CellColors");
        }
        meshDataWriter.Denominator = 1.0;
        this->MeshArraysDescriptor.Colors.NumComponents = cellColors->GetNumberOfComponents();
        this->MeshArraysDescriptor.Colors.NumTuples = cellColors->GetNumberOfTuples();
      }
      else
      {
        vtkDebugWithObjectMacro(mapper, << "Skipping cell colors upload");
        meshDataWriter.ByteOffset += sizeof(vtkTypeFloat32) * cellColors->GetDataSize();
      }
    }
    if (meshDataWriter.NumberOfBytesWritten > 0)
    {
      // This means something was actually written into a WebGPU buffer.
      this->MeshData.BuildTimeStamp.Modified();
    }
    wgpuConfiguration->WriteBuffer(this->AttributeDescriptorData.Buffer.Get(), 0,
      &this->MeshArraysDescriptor, sizeof(this->MeshArraysDescriptor),
      meshAttrDescriptorLabel.c_str());
    this->AttributeDescriptorData.BuildTimeStamp.Modified();

    vtkSmartPointer<vtkWebGPURenderTextureDeviceResource> deviceTextureRc;
    if (auto* propertyKeys = actor->GetPropertyKeys())
    {
      if (propertyKeys->Has(vtkProp::GENERAL_TEXTURE_UNIT()))
      {
        const int textureUnit = propertyKeys->Get(vtkProp::GENERAL_TEXTURE_UNIT());
        if (this->ActorTextureUnit != textureUnit)
        {
          vtkLogF(TRACE, "Texture unit changed from %d to %d", this->ActorTextureUnit, textureUnit);
          this->TextureBindTime.Modified();
          // Update last used texture unit
          this->ActorTextureUnit = textureUnit;
          recreateMeshBindGroup = true;
        }
      }
    }
    deviceTextureRc = wgpuTextureCache->GetRenderTexture(this->ActorTextureUnit);
    if (deviceTextureRc && (this->TextureBindTime < deviceTextureRc->GetMTime()))
    {
      vtkLogF(TRACE, "Texture %d modified, updating bind group", this->ActorTextureUnit);
      this->TextureBindTime.Modified();
      recreateMeshBindGroup = true;
    }
    if (recreateMeshBindGroup)
    {
      const auto& device = wgpuConfiguration->GetDevice();
      const auto& layout = this->MeshAttributeBindGroupLayout =
        this->CreateMeshAttributeBindGroupLayout(
          device, "MeshAttributeBindGroup_LAYOUT", deviceTextureRc);
      std::vector<WGPUBindGroupEntry> entries;
      const vtkWebGPUBindGroupInternals::BindingInitializationHelper mapper2DStateInitializer{ 0,
        this->Mapper2DStateData.Buffer, 0 };
      entries.push_back(mapper2DStateInitializer.GetAsBinding());
      const vtkWebGPUBindGroupInternals::BindingInitializationHelper attributeDescriptorInitializer{
        1, this->AttributeDescriptorData.Buffer, 0
      };
      entries.push_back(attributeDescriptorInitializer.GetAsBinding());
      const vtkWebGPUBindGroupInternals::BindingInitializationHelper meshDataInitializer{ 2,
        this->MeshData.Buffer, 0 };
      entries.push_back(meshDataInitializer.GetAsBinding());
      if (deviceTextureRc)
      {
        WGPUBindGroupEntry samplerEntry = deviceTextureRc->MakeSamplerBindGroupEntry(3);
        entries.push_back(samplerEntry);
        WGPUBindGroupEntry textureEntry = deviceTextureRc->MakeTextureViewBindGroupEntry(4);
        entries.push_back(textureEntry);
      }
      this->MeshAttributeBindGroup =
        vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(
          device, layout, entries, "MeshAttributeBindGroup"));
      this->RebuildGraphicsPipelines = true;
      // Invalidate render bundle because bindgroup was recreated.
      wgpuRenderer->InvalidateBundle();
    }
  }

  constexpr int kNumTopologyTypes = vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES;
  std::array<vtkTypeUInt32*, kNumTopologyTypes> vertexCounts;
  // Local WGPUBuffer storage the converter can write into; results are copied back into the
  // owning handle members afterwards.
  std::array<WGPUBuffer, kNumTopologyTypes> connectivityBufferStorage;
  std::array<WGPUBuffer, kNumTopologyTypes> cellIdBufferStorage;
  std::array<WGPUBuffer, kNumTopologyTypes> cellIdOffsetUniformBufferStorage;
  std::array<WGPUBuffer*, kNumTopologyTypes> connectivityBuffers;
  std::array<WGPUBuffer*, kNumTopologyTypes> cellIdBuffers;
  std::array<WGPUBuffer*, kNumTopologyTypes> edgeArrayBuffers;
  std::array<WGPUBuffer*, kNumTopologyTypes> cellIdOffsetUniformBuffers;
  for (int i = 0; i < kNumTopologyTypes; ++i)
  {
    auto& bgInfo = this->TopologyBindGroupInfos[i];
    vertexCounts[i] = &(bgInfo.VertexCount);
    connectivityBufferStorage[i] = bgInfo.ConnectivityBuffer.Get();
    cellIdBufferStorage[i] = bgInfo.CellIdBuffer.Get();
    cellIdOffsetUniformBufferStorage[i] = bgInfo.CellIdOffsetUniformBuffer.Get();
    connectivityBuffers[i] = &connectivityBufferStorage[i];
    cellIdBuffers[i] = &cellIdBufferStorage[i];
    // A null slot tells the converter not to compute an edge array. The 2D
    // mapper never renders edges, so it must stay null.
    edgeArrayBuffers[i] = nullptr;
    cellIdOffsetUniformBuffers[i] = &cellIdOffsetUniformBufferStorage[i];
  }
  bool updateTopologyBindGroup = this->CellConverter->DispatchMeshToPrimitiveComputePipeline(
    wgpuConfiguration, input, VTK_SURFACE, vertexCounts, connectivityBuffers, cellIdBuffers,
    edgeArrayBuffers, cellIdOffsetUniformBuffers);
  for (int i = 0; i < kNumTopologyTypes; ++i)
  {
    auto& bgInfo = this->TopologyBindGroupInfos[i];
    // The converter hands back a reference that the caller owns, so adopt it. A slot it left
    // alone still holds the handle's own buffer, which must not be adopted twice.
    if (connectivityBufferStorage[i] != bgInfo.ConnectivityBuffer.Get())
    {
      bgInfo.ConnectivityBuffer = vtkWebGPU::Buffer::Acquire(connectivityBufferStorage[i]);
    }
    if (cellIdBufferStorage[i] != bgInfo.CellIdBuffer.Get())
    {
      bgInfo.CellIdBuffer = vtkWebGPU::Buffer::Acquire(cellIdBufferStorage[i]);
    }
    if (cellIdOffsetUniformBufferStorage[i] != bgInfo.CellIdOffsetUniformBuffer.Get())
    {
      bgInfo.CellIdOffsetUniformBuffer =
        vtkWebGPU::Buffer::Acquire(cellIdOffsetUniformBufferStorage[i]);
    }
  }

  // Rebuild topology bind group if required (when VertexCount > 0)
  for (int i = 0; i < vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES; ++i)
  {
    auto& bgInfo = this->TopologyBindGroupInfos[i];
    // setup bind group
    if (updateTopologyBindGroup && bgInfo.VertexCount > 0)
    {
      const auto& device = wgpuConfiguration->GetDevice();
      bool homogeneousCellSize = bgInfo.CellIdBuffer == nullptr;
      vtkWebGPU::BindGroupLayout layout = this->CreateTopologyBindGroupLayout(
        device, "TopologyBindGroup_LAYOUT", homogeneousCellSize);
      if (homogeneousCellSize)
      {
        bgInfo.BindGroup =
          vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(device, layout,
            {
              // clang-format off
          { 0, bgInfo.ConnectivityBuffer, 0},
          { 2, bgInfo.CellIdOffsetUniformBuffer, 0},
              // clang-format on
            },
            "TopologyBindGroup"));
      }
      else
      {
        bgInfo.BindGroup =
          vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(device, layout,
            {
              // clang-format off
          { 0, bgInfo.ConnectivityBuffer, 0},
          { 1, bgInfo.CellIdBuffer, 0},
              // clang-format on
            },
            "TopologyBindGroup"));
      }
      this->RebuildGraphicsPipelines = true;
    }
    else if (bgInfo.VertexCount == 0)
    {
      // Most meshes never use most topology source types. a rectangle has
      // polygons and nothing else, so this branch is reached every frame for
      // the unused ones. Only report a rebuild when there was something left to
      // tear down, otherwise the pipelines, and with them the renderer's bundle,
      // are thrown away on every single draw.
      const bool hadResources = bgInfo.ConnectivityBuffer || bgInfo.CellIdBuffer ||
        bgInfo.CellIdOffsetUniformBuffer || bgInfo.BindGroup;
      if (bgInfo.ConnectivityBuffer)
      {
        wgpuBufferDestroy(bgInfo.ConnectivityBuffer);
        bgInfo.ConnectivityBuffer = nullptr;
      }
      if (bgInfo.CellIdBuffer)
      {
        wgpuBufferDestroy(bgInfo.CellIdBuffer);
        bgInfo.CellIdBuffer = nullptr;
      }
      if (bgInfo.CellIdOffsetUniformBuffer)
      {
        wgpuBufferDestroy(bgInfo.CellIdOffsetUniformBuffer);
        bgInfo.CellIdOffsetUniformBuffer = nullptr;
      }
      bgInfo.BindGroup = nullptr;
      if (hadResources)
      {
        this->RebuildGraphicsPipelines = true;
      }
    }
  }

  const vtkMTimeType shaderMTime =
    vtkWebGPUSlangInternals::GetRequestMTime(actor->GetShaderProperty());
  auto renderTexture = this->ActorTextureUnit >= 0
    ? wgpuTextureCache->GetRenderTexture(this->ActorTextureUnit)
    : nullptr;
  const bool textured = renderTexture != nullptr;
  // The Slang program declares the texture as Texture2D<float4>, which is the WGSL's
  // texture_2d<f32>. Whether it can be filtered is up to the bind group layout and the sampler,
  // which the texture's device resource makes for both shaders.
  this->SlangTextureSupported = !textured ||
    renderTexture->GetSampleType() == vtkWebGPUTextureDeviceResource::FLOAT ||
    renderTexture->GetSampleType() == vtkWebGPUTextureDeviceResource::UNFILTERABLE_FLOAT;
  // With FXAA, the overlay props draw into the render window rather than into the color texture
  // of an image processing stage.
  const WGPUTextureFormat colorFormat = wgpuRenderer->GetOverlayColorTextureFormat();
  if (colorFormat != this->LastColorTextureFormat)
  {
    this->LastColorTextureFormat = colorFormat;
    this->RebuildGraphicsPipelines = true;
  }
  if (shaderMTime != this->LastShaderPropertyMTime || textured != this->SlangTextured)
  {
    this->LastShaderPropertyMTime = shaderMTime;
    this->RebuildGraphicsPipelines = true;
  }
  if (!this->Slang.Plan.Resources.empty() &&
    this->Slang.UpdateTextures(
      vtkRenderer::SafeDownCast(viewport), actor->GetShaderProperty(), nullptr, mapper))
  {
    this->RebuildGraphicsPipelines = true;
  }

  if (this->RebuildGraphicsPipelines)
  {
    const auto& device = wgpuConfiguration->GetDevice();
    this->SlangTextured = textured;
    this->SlangEnabled = this->PrepareSlang(actor, viewport, wgpuConfiguration, mapper);
    auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

    vtkWebGPURenderPipelineDescriptorInternals descriptor;
    descriptor.vertex.bufferCount = 0;
    descriptor.vertex.entryPoint = WGPUStringView{ "main", WGPU_STRLEN };
    descriptor.cFragment.entryPoint = WGPUStringView{ "main", WGPU_STRLEN };
    descriptor.EnableBlending(0);
    descriptor.cTargets[0].format = colorFormat;
    ///@{ TODO: Only for valid depth stencil formats
    auto depthState = descriptor.EnableDepthStencil(wgpuRenderWindow->GetDepthStencilFormat());
    // Overlay geometry is painter-ordered: it is drawn in the order the props
    // were added, and must not occlude anything drawn after it. Writing depth
    // would - a label drawn before a background-location image punches a hole in
    // it the shape of the label's own quad, transparent pixels included.
    depthState->depthWriteEnabled = WGPUOptionalBool_False;
    // LessEqual, matching OpenGL's GL_LEQUAL. Props with a background display
    // location sit at the far plane, which is what the depth attachment is
    // cleared to, so a strict Less test discards them entirely.
    depthState->depthCompare = WGPUCompareFunction_LessEqual;
    ///@}
    // Prepare selection ids output.
    descriptor.cTargets[1].format = wgpuRenderWindow->GetPreferredSelectorIdsTextureFormat();
    descriptor.cFragment.targetCount++;
    descriptor.DisableBlending(1);

    // Update local parameters that decide whether a pipeline must be rebuilt.
    this->RebuildGraphicsPipelines = false;
    descriptor.primitive.cullMode = WGPUCullMode_None;

    std::vector<vtkWebGPU::BindGroupLayout> basicBGLayouts = { this->MeshAttributeBindGroupLayout };

    for (int i = 0; i < GraphicsPipeline2DType::NUM_GFX_PIPELINE_2D_NB_TYPES; ++i)
    {
      auto pipelineType = GraphicsPipeline2DType(i);
      const bool homogeneousCellSize = IsPipelineForHomogeneousCellSize(pipelineType);
      auto bgls = basicBGLayouts;
      bgls.emplace_back(this->CreateTopologyBindGroupLayout(
        device, "TopologyBindGroupLayout", homogeneousCellSize));
      if (this->SlangBindGroupLayout)
      {
        bgls.emplace_back(this->SlangBindGroupLayout);
      }
      std::vector<WGPUBindGroupLayout> cBgls;
      cBgls.reserve(bgls.size());
      for (const auto& b : bgls)
      {
        cBgls.push_back(b);
      }
      // Bind the layout to a local: the descriptor only stores the raw handle,
      // so something has to keep it alive until the pipeline is created below.
      vtkWebGPU::PipelineLayout pipelineLayout =
        vtkWebGPU::PipelineLayout::Acquire(vtkWebGPUPipelineLayoutInternals::MakePipelineLayout(
          device, cBgls, "vtkPolyDataMapper2DPipelineLayout"));
      descriptor.layout = pipelineLayout;
      const std::string pipelineLabel = this->GetGraphicsPipelineTypeAsString(pipelineType);
      descriptor.label = vtkWebGPUMakeStringView(pipelineLabel);
      descriptor.primitive.topology = this->GraphicsPipeline2DPrimitiveTypes[i];
      std::string vertexShaderSource = vtkPolyData2DVSWGSL;
      std::string fragmentShaderSource = vtkPolyData2DFSWGSL;
      this->ApplyShaderReplacements(
        pipelineType, vertexShaderSource, fragmentShaderSource, wgpuRenderWindow, actor);
      descriptor.vertex.entryPoint = WGPUStringView{ "main", WGPU_STRLEN };
      descriptor.cFragment.entryPoint = WGPUStringView{ "main", WGPU_STRLEN };
      std::string slangShaders;
      if (this->SlangEnabled && this->BuildSlang(pipelineType, actor, slangShaders, mapper))
      {
        vertexShaderSource = slangShaders;
        fragmentShaderSource = std::move(slangShaders);
        descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
        descriptor.cFragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
      }
      // generate a unique key for the pipeline descriptor and shader source pointer
      this->GraphicsPipeline2DKeys[i] = wgpuPipelineCache->GetPipelineKey(
        (&descriptor), vertexShaderSource.c_str(), fragmentShaderSource.c_str());
      // create a pipeline if it does not already exist
      if (wgpuPipelineCache->GetRenderPipeline(this->GraphicsPipeline2DKeys[i]) == nullptr)
      {
        wgpuPipelineCache->CreateRenderPipeline((&descriptor), wgpuRenderWindow,
          vertexShaderSource.c_str(), fragmentShaderSource.c_str());
      }
    }
    // Invalidate render bundle because pipeline was recreated.
    wgpuRenderer->InvalidateBundle();
  }

  if (this->WrittenPropId != this->PropId && this->Mapper2DStateData.Buffer != nullptr)
  {
    this->State.PropId = this->PropId;
    this->WrittenPropId = this->PropId;
    wgpuConfiguration->WriteBuffer(this->Mapper2DStateData.Buffer.Get(), 0, &(this->State),
      sizeof(Mapper2DState), "Mapper2DState");
  }
  if (this->SlangEnabled)
  {
    this->Slang.Upload(wgpuConfiguration, actor->GetShaderProperty(), mapper);
  }
}

//------------------------------------------------------------------------------
std::vector<std::pair<std::string, std::string>>
vtkWebGPUPolyDataMapper2DInternals::GetSlangDefines(GraphicsPipeline2DType pipelineType) const
{
  std::vector<std::pair<std::string, std::string>> defines;
  switch (pipelineType)
  {
    case GFX_PIPELINE_2D_POINTS:
    case GFX_PIPELINE_2D_POINTS_HOMOGENEOUS_CELL_SIZE:
      defines.emplace_back("VTK_2D_POINTS", "1");
      break;
    case GFX_PIPELINE_2D_LINES:
    case GFX_PIPELINE_2D_LINES_HOMOGENEOUS_CELL_SIZE:
      defines.emplace_back("VTK_2D_LINES", "1");
      break;
    default:
      defines.emplace_back("VTK_2D_TRIANGLES", "1");
      break;
  }
  if (IsPipelineForHomogeneousCellSize(pipelineType))
  {
    defines.emplace_back("VTK_HOMOGENEOUS_CELL_SIZE", "1");
  }
  if (this->SlangTextured)
  {
    defines.emplace_back("VTK_2D_TEXTURE", "1");
  }
  defines.emplace_back("VTK_2D_USE_CELL_COLOR_BIT", vtk::to_string(BIT_POSITION_USE_CELL_COLOR));
  defines.emplace_back("VTK_2D_USE_POINT_COLOR_BIT", vtk::to_string(BIT_POSITION_USE_POINT_COLOR));
  return defines;
}

namespace
{
//------------------------------------------------------------------------------
const vtkWebGPUSlangInternals::Program& Slang2DProgram()
{
  static const vtkWebGPUSlangInternals::Program program{ vtkPolyData2DSlang,
    { "vertexMain", "fragmentMain" }, 2, vtkWebGPUSlangInternals::ParameterBinding };
  return program;
}
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper2DInternals::PrepareSlang(vtkActor2D* actor, vtkViewport* viewport,
  vtkWebGPUConfiguration* configuration, vtkObject* reporter)
{
  vtkShaderProperty* property = actor->GetShaderProperty();
  vtkWebGPUSlangInternals::Parameters parameters;
  bool enabled = false;
  std::string error, customizationError;
  if (vtkWebGPUSlangInternals::IsRequested(property))
  {
    vtkWebGPUSlangInternals::ReportIgnoredSpecializations(
      reporter, Slang2DProgram(), property, this->SlangIgnoredSpecializations);
    std::string wgsl;
    enabled = vtkWebGPUSlangInternals::Compile(Slang2DProgram(), property,
      this->GetSlangDefines(GFX_PIPELINE_2D_TRIANGLES), wgsl, parameters, error, std::string(),
      &customizationError);
    if (enabled && !this->SlangTextureSupported)
    {
      enabled = false;
      error = "the 2D Slang shader does not sample depth or integer textures";
    }
    if (!enabled)
    {
      if (error != this->SlangCompileError)
      {
        vtkErrorWithObjectMacro(
          reporter, << "Slang 2D shading: " << error << "; using the WGSL shaders.");
      }
      parameters = {};
    }
    else if (!customizationError.empty() && customizationError != this->SlangCompileError)
    {
      vtkErrorWithObjectMacro(reporter,
        << "Slang 2D shading: " << customizationError << "; using the program's default types.");
    }
  }
  this->SlangCompileError = enabled ? customizationError : error;
  if (parameters != this->Slang.Plan)
  {
    this->Slang.Plan = std::move(parameters);
    this->Slang.CreateBuffers(configuration, "PolyDataMapper2D");
  }
  this->Slang.UpdateTextures(
    vtkRenderer::SafeDownCast(viewport), actor->GetShaderProperty(), nullptr, reporter);
  for (const auto& resource : this->Slang.Plan.Resources)
  {
    enabled = enabled && this->Slang.HasTexture(resource);
  }
  std::vector<WGPUBindGroupLayoutEntry> layoutEntries;
  this->Slang.AppendLayoutEntries(
    layoutEntries, static_cast<WGPUShaderStage>(WGPUShaderStage_Vertex | WGPUShaderStage_Fragment));
  if (layoutEntries.empty())
  {
    this->SlangBindGroupLayout = nullptr;
    this->SlangBindGroup = nullptr;
    return enabled;
  }
  const auto& device = configuration->GetDevice();
  this->SlangBindGroupLayout =
    vtkWebGPU::BindGroupLayout::Acquire(vtkWebGPUBindGroupLayoutInternals::MakeBindGroupLayout(
      device, layoutEntries, "PolyDataMapper2DSlangLayout"));
  std::vector<WGPUBindGroupEntry> entries;
  this->Slang.AppendBindGroupEntries(entries);
  this->SlangBindGroup = vtkWebGPU::BindGroup::Acquire(vtkWebGPUBindGroupInternals::MakeBindGroup(
    device, this->SlangBindGroupLayout, entries, "PolyDataMapper2DSlang"));
  return enabled;
}

//------------------------------------------------------------------------------
bool vtkWebGPUPolyDataMapper2DInternals::BuildSlang(
  GraphicsPipeline2DType pipelineType, vtkActor2D* actor, std::string& wgsl, vtkObject* reporter)
{
  std::string error, customizationError;
  vtkWebGPUSlangInternals::Parameters parameters;
  if (!vtkWebGPUSlangInternals::Compile(Slang2DProgram(), actor->GetShaderProperty(),
        this->GetSlangDefines(pipelineType), wgsl, parameters, error,
        std::string("vtkWebGPUPolyDataMapper2D-") + GetGraphicsPipelineTypeAsString(pipelineType),
        &customizationError))
  {
    vtkErrorWithObjectMacro(
      reporter, << "Slang 2D shading: " << error << "; using the WGSL shaders.");
    return false;
  }
  if (!customizationError.empty() && customizationError != this->SlangCompileError)
  {
    vtkErrorWithObjectMacro(
      reporter, << "Slang 2D shading for " << GetGraphicsPipelineTypeAsString(pipelineType) << ": "
                << customizationError << "; using the program's default types.");
  }
  return parameters == this->Slang.Plan;
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::RecordDrawCommands(
  vtkViewport* viewport, const WGPURenderPassEncoder& encoder)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(viewport->GetVTKWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  wgpuRenderPassEncoderSetBindGroup(encoder, 0, this->MeshAttributeBindGroup, 0, nullptr);
  if (this->SlangBindGroupLayout && this->SlangBindGroup)
  {
    wgpuRenderPassEncoderSetBindGroup(encoder, 2, this->SlangBindGroup, 0, nullptr);
  }
  for (const auto& pipelineMapping : this->PipelineBindGroupCombos)
  {
    const auto& pipelineType = pipelineMapping.first;
    const auto& pipelineKey = this->GraphicsPipeline2DKeys[pipelineType];
    const auto topologySourceType = pipelineMapping.second;
    const auto& bgInfo = this->TopologyBindGroupInfos[topologySourceType];
    if (bgInfo.VertexCount == 0)
    {
      continue;
    }
    if (IsPipelineForHomogeneousCellSize(pipelineType) && bgInfo.CellIdBuffer != nullptr)
    {
      continue;
    }
    if (!IsPipelineForHomogeneousCellSize(pipelineType) && bgInfo.CellIdBuffer == nullptr)
    {
      continue;
    }

    wgpuRenderPassEncoderSetPipeline(encoder, wgpuPipelineCache->GetRenderPipeline(pipelineKey));
    const auto& pipelineLabel = this->GetGraphicsPipelineTypeAsString(pipelineType);
    vtkScopedEncoderDebugGroup(encoder, pipelineLabel);

    wgpuRenderPassEncoderSetBindGroup(encoder, 1, bgInfo.BindGroup, 0, nullptr);
    const auto topologyBGInfoName =
      vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(topologySourceType);
    vtkScopedEncoderDebugGroup(encoder, topologyBGInfoName);
    switch (topologySourceType)
    {
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS:
        wgpuRenderPassEncoderDraw(encoder, /*vertexCount=*/4,
          /*instanceCount=*/bgInfo.VertexCount, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES:
        wgpuRenderPassEncoderDraw(encoder, /*vertexCount=*/4,
          /*instanceCount=*/bgInfo.VertexCount / 2, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS:
        wgpuRenderPassEncoderDraw(encoder, /*vertexCount=*/bgInfo.VertexCount,
          /*instanceCount=*/1, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES:
      default:
        break;
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUPolyDataMapper2DInternals::RecordDrawCommands(
  vtkViewport* viewport, const WGPURenderBundleEncoder& encoder)
{
  auto* wgpuRenderWindow = vtkWebGPURenderWindow::SafeDownCast(viewport->GetVTKWindow());
  auto* wgpuPipelineCache = wgpuRenderWindow->GetWGPUPipelineCache();

  wgpuRenderBundleEncoderSetBindGroup(encoder, 0, this->MeshAttributeBindGroup, 0, nullptr);
  if (this->SlangBindGroupLayout && this->SlangBindGroup)
  {
    wgpuRenderBundleEncoderSetBindGroup(encoder, 2, this->SlangBindGroup, 0, nullptr);
  }
  for (const auto& pipelineMapping : this->PipelineBindGroupCombos)
  {
    const auto& pipelineType = pipelineMapping.first;
    const auto& pipelineKey = this->GraphicsPipeline2DKeys[pipelineType];
    const auto topologySourceType = pipelineMapping.second;
    const auto& bgInfo = this->TopologyBindGroupInfos[topologySourceType];
    if (bgInfo.VertexCount == 0)
    {
      continue;
    }
    if (IsPipelineForHomogeneousCellSize(pipelineType) && bgInfo.CellIdBuffer != nullptr)
    {
      continue;
    }
    if (!IsPipelineForHomogeneousCellSize(pipelineType) && bgInfo.CellIdBuffer == nullptr)
    {
      continue;
    }

    wgpuRenderBundleEncoderSetPipeline(encoder, wgpuPipelineCache->GetRenderPipeline(pipelineKey));
    const auto& pipelineLabel = this->GetGraphicsPipelineTypeAsString(pipelineType);
    vtkScopedEncoderDebugGroup(encoder, pipelineLabel);

    wgpuRenderBundleEncoderSetBindGroup(encoder, 1, bgInfo.BindGroup, 0, nullptr);
    const auto topologyBGInfoName =
      vtkWebGPUCellToPrimitiveConverter::GetTopologySourceTypeAsString(topologySourceType);
    vtkScopedEncoderDebugGroup(encoder, topologyBGInfoName);
    switch (topologySourceType)
    {
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_VERTS:
        wgpuRenderBundleEncoderDraw(encoder, /*vertexCount=*/4,
          /*instanceCount=*/bgInfo.VertexCount, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_LINES:
        wgpuRenderBundleEncoderDraw(encoder, /*vertexCount=*/4,
          /*instanceCount=*/bgInfo.VertexCount / 2, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::TOPOLOGY_SOURCE_POLYGONS:
        wgpuRenderBundleEncoderDraw(encoder, /*vertexCount=*/bgInfo.VertexCount,
          /*instanceCount=*/1, /*firstVertex=*/0, /*firstInstance=*/0);
        break;
      case vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES:
      default:
        break;
    }
  }
}

VTK_ABI_NAMESPACE_END
