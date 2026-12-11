// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkOpenGLPointGaussianMapper.h"

#include "vtkOpenGLHelper.h"

#include "vtkArrayDispatch.h"
#include "vtkBoundingBox.h"
#include "vtkCamera.h"
#include "vtkCellArray.h"
#include "vtkCommand.h"
#include "vtkCompositeDataIterator.h"
#include "vtkCompositeDataPipeline.h"
#include "vtkCompositeDataSet.h"
#include "vtkDataArrayRange.h"
#include "vtkDataObjectTreeIterator.h"
#include "vtkFloatArray.h"
#include "vtkGarbageCollector.h"
#include "vtkHardwareSelector.h"
#include "vtkInformation.h"
#include "vtkLogger.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkOpenGLActor.h"
#include "vtkOpenGLBufferObject.h"
#include "vtkOpenGLCamera.h"
#include "vtkOpenGLIndexBufferObject.h"
#include "vtkOpenGLPolyDataMapper.h"
#include "vtkOpenGLRenderWindow.h"
#include "vtkOpenGLRenderer.h"
#include "vtkOpenGLResourceFreeCallback.h"
#include "vtkOpenGLShaderCache.h"
#include "vtkOpenGLState.h"
#include "vtkOpenGLVertexArrayObject.h"
#include "vtkOpenGLVertexBufferObject.h"
#include "vtkOpenGLVertexBufferObjectGroup.h"
#include "vtkOverrideAttribute.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkProperty.h"
#include "vtkShader.h"
#include "vtkShaderProgram.h"
#include "vtkStringFormatter.h"
#include "vtkTextureObject.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWeakPointer.h"

#include "vtkPointGaussianBitonicSortFunctions.h"
#include "vtkPointGaussianBitonicSortGlobalDisperseCS.h"
#include "vtkPointGaussianBitonicSortGlobalFlipCS.h"
#include "vtkPointGaussianBitonicSortLocalDisperseCS.h"
#include "vtkPointGaussianBitonicSortLocalSortCS.h"
#include "vtkPointGaussianComputeDepthCS.h"
#include "vtkPointGaussianGS.h"
#include "vtkPointGaussianVS.h"

#include "vtk_glad.h"

#include "vtkOpenGLPointGaussianMapperHelper.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>

VTK_ABI_NAMESPACE_BEGIN

// Rendering paths and spherical harmonics adapted from F3D's
// vtkF3DPointSplatMapper. See F3D_LICENSE.txt for attribution and license.
struct vtkOpenGLPointGaussianMapperHelper::vtkInternals
{
  vtkNew<vtkTextureObject> SphericalHarmonicsTexture;
  vtkNew<vtkTextureObject> InstanceTexture;
  int InstanceTextureWidth = 0;
  vtkNew<vtkUnsignedCharArray> InstanceIds;
  int SphericalHarmonicsDegree = 0;
  int MaxTextureSize = 0;
  std::vector<unsigned int> PointIds;
  std::vector<unsigned int> SortedIds;
  // PointIds in ascending order, built on the first CPU sort after a rebuild.
  std::vector<unsigned int> CanonicalPointIds;
  bool CanonicalPointIdsValid = false;
  std::vector<unsigned int> SortScratch;
  std::vector<std::uint64_t> DepthKeys;
  double LastDirection[3] = { 0.0, 0.0, 0.0 };
  bool Sorted = false;
  bool GPUIndicesPadded = false;
  // Set when a compute program fails to build, so later sorts go straight to
  // the CPU instead of compiling again. Reset when graphics resources are released.
  bool GPUSortFailed = false;
  // Gaussian attributes to pack into InstanceTexture, cleared once packed.
  std::map<std::string, vtkSmartPointer<vtkDataArray>> InstanceAttributes;
  // Instanced colors are also kept as a VBO: the superclass emits the color
  // shader code only when a "scalarColor" VBO exists.
  vtkSmartPointer<vtkDataArray> InstanceColors;
  vtkNew<vtkOpenGLBufferObject> DepthBuffer;
  vtkNew<vtkShaderProgram> DepthProgram;
  // GPU bitonic sorting uses four different compute shaders, one for each operation
  std::array<vtkSmartPointer<vtkShaderProgram>, 4> SortPrograms;
};

struct vtkOpenGLPointGaussianMapper::vtkInternals
{
  // One decoded PLY copy per input leaf, retained across helper rebuilds. Input
  // is weak so the cache does not keep the source dataset alive; InputTime
  // determines when Output must be decoded again. Used marks entries visited
  // during a helper rebuild so entries for removed leaves can be discarded.
  struct DecodedInput
  {
    vtkWeakPointer<vtkPolyData> Input;
    vtkMTimeType InputTime = 0;
    vtkSmartPointer<vtkPolyData> Output;
    bool Used = false;
  };
  std::map<vtkPolyData*, DecodedInput> DecodedInputs;
};

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkOpenGLPointGaussianMapperHelper);

//------------------------------------------------------------------------------
vtkOpenGLPointGaussianMapperHelper::vtkOpenGLPointGaussianMapperHelper()
  : Internals(new vtkInternals)
{
  this->Owner = nullptr;
  this->UsingPoints = false;
  this->BoundScale = 0.0;
  this->FlatIndex = 1;
  this->OpacityTable = nullptr;
  this->ScaleTable = nullptr;
  this->OpacityScale = 1.0;
  this->ScaleScale = 1.0;
  this->OpacityOffset = 0.0;
  this->ScaleOffset = 0.0;
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "UsingPoints: " << (this->UsingPoints ? "true" : "false") << endl;
  os << indent << "BoundScale: " << this->BoundScale << endl;
  os << indent << "FlatIndex: " << this->FlatIndex << endl;
  os << indent << "OpacityScale: " << this->OpacityScale << endl;
  os << indent << "ScaleScale: " << this->ScaleScale << endl;
  os << indent << "OpacityOffset: " << this->OpacityOffset << endl;
  os << indent << "ScaleOffset: " << this->ScaleOffset << endl;
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::GetShaderTemplate(
  std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer* ren, vtkActor* actor)
{
  this->Superclass::GetShaderTemplate(shaders, ren, actor);

  if (this->Owner->GetScaleFactor() == 0.0)
  {
    this->UsingPoints = true;
  }
  else
  {
    this->UsingPoints = false;
    // for splats use a special shader that handles the offsets
    shaders[vtkShader::Vertex]->SetSource(vtkPointGaussianVS);
    shaders[vtkShader::Geometry]->SetSource(this->UseInstancing() ? "" : vtkPointGaussianGS);
  }
}

void vtkOpenGLPointGaussianMapperHelper::ReplaceShaderPositionVC(
  std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer* ren, vtkActor* actor)
{
  if (!this->UsingPoints)
  {
    std::string VSSource = shaders[vtkShader::Vertex]->GetSource();
    std::string FSSource = shaders[vtkShader::Fragment]->GetSource();

    if (this->UseInstancing())
    {
      vtkShaderProgram::Substitute(VSSource, "//VTK::PositionVC::Dec",
        "uniform float boundScale;\n"
        "in vec4 pointIdMC;\n"
        "int pointId;\n"
        "out vec2 offsetVCVSOutput;\n"
        "flat out int primitiveId;\n");
      vtkShaderProgram::Substitute(VSSource, "//VTK::PositionVC::Impl", R"(
  vec2 offsets[4] = vec2[](vec2(-boundScale, -boundScale),
                          vec2(boundScale, -boundScale),
                          vec2(-boundScale, boundScale),
                          vec2(boundScale, boundScale));
  offsetVCVSOutput = offsets[gl_VertexID % 4];
  vec4 posNDC = posDC / posDC.w;
  gl_Position = vec4(posNDC.xy + transform * offsetVCVSOutput, posNDC.zw);
  primitiveId = gl_InstanceID;
)");
      vtkShaderProgram::Substitute(
        FSSource, "//VTK::PositionVC::Dec", "flat in int primitiveId;\n//VTK::PositionVC::Dec");
    }
    else
    {
      vtkShaderProgram::Substitute(
        VSSource, "//VTK::PositionVC::Dec", "out mat2 transformVCVSOutput;");
      vtkShaderProgram::Substitute(VSSource, "//VTK::PositionVC::Impl",
        "transformVCVSOutput = transform;\n  gl_Position = posDC;");
    }

    vtkShaderProgram::Substitute(FSSource, "//VTK::PositionVC::Dec", "in vec2 offsetVCVSOutput;");

    vtkShaderProgram::Substitute(VSSource, "//VTK::Camera::Dec",
      "uniform mat4 VCDCMatrix;\n"
      "uniform mat4 MCVCMatrix;");

    if (this->UseKnownArrays() || this->Owner->GetAnisotropic())
    {
      vtkShaderProgram::Substitute(VSSource, "//VTK::Covariance::Dec",
        "in vec3 radiusMC;\n"
        "in vec4 rotationMC;");

      vtkShaderProgram::Substitute(VSSource, "//VTK::Covariance::Impl",
        "mat3 cov = T * computeCov3D(radiusMC, rotationMC) * transpose(T);");
    }
    else
    {
      vtkShaderProgram::Substitute(VSSource, "//VTK::Covariance::Dec", "in float radiusMC;");

      vtkShaderProgram::Substitute(VSSource, "//VTK::Covariance::Impl",
        "float radius = scaleFactor * radiusMC;\n"
        "mat3 cov = (radius * radius) * T * transpose(T);");
    }

    shaders[vtkShader::Vertex]->SetSource(VSSource);
    shaders[vtkShader::Fragment]->SetSource(FSSource);
  }

  this->Superclass::ReplaceShaderPositionVC(shaders, ren, actor);
  if (this->UseInstancing())
  {
    std::string source = shaders[vtkShader::Vertex]->GetSource();
    vtkShaderProgram::Substitute(
      source, "in vec4 vertexMC;", "vec4 vertexMC;\nuniform highp sampler2DArray splatAttributes;");
    vtkShaderProgram::Substitute(source, "in vec4 scalarColor;", "vec4 scalarColor;");
    vtkShaderProgram::Substitute(source, "in vec3 radiusMC;", "vec3 radiusMC;");
    vtkShaderProgram::Substitute(source, "in float radiusMC;", "float radiusMC;");
    vtkShaderProgram::Substitute(source, "in vec4 rotationMC;", "vec4 rotationMC;");
    std::ostringstream fetch;
    fetch << R"(
  // The only per-instance attribute is the original point ID, packed as four
  // normalized bytes. All Gaussian attributes remain in their original order.
  uvec4 idBytes = uvec4(round(pointIdMC * 255.0));
  pointId = int(idBytes.x | (idBytes.y << 8u) | (idBytes.z << 16u) | (idBytes.w << 24u));
  ivec2 splatTexel = ivec2(pointId % )"
          << this->Internals->InstanceTextureWidth << ", pointId / "
          << this->Internals->InstanceTextureWidth << R"();
  vertexMC = texelFetch(splatAttributes, ivec3(splatTexel, 0), 0);
)";
    const bool anisotropic = this->UseKnownArrays() || this->Owner->GetAnisotropic();
    fetch << "  radiusMC = texelFetch(splatAttributes, ivec3(splatTexel, 1), 0)."
          << (anisotropic ? "xyz" : "x") << ";\n";
    if (anisotropic)
    {
      fetch << "  rotationMC = texelFetch(splatAttributes, ivec3(splatTexel, 2), 0);\n";
    }
    if (this->VBOs->GetNumberOfComponents("scalarColor"))
    {
      fetch << "  scalarColor = texelFetch(splatAttributes, ivec3(splatTexel, 3), 0);\n";
    }
    vtkShaderProgram::Substitute(source, "//VTK::Splat::Impl", fetch.str());
    shaders[vtkShader::Vertex]->SetSource(source);
  }
}

void vtkOpenGLPointGaussianMapperHelper::ReplaceShaderColor(
  std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer* ren, vtkActor* actor)
{
  if (this->VBOs->GetNumberOfComponents("scalarColor") != 0 && !this->DrawingVertices)
  {
    std::string VSSource = shaders[vtkShader::Vertex]->GetSource();

    if (this->Internals->SphericalHarmonicsDegree > 0)
    {
      vtkShaderProgram::Substitute(VSSource, "//VTK::Color::Dec",
        "//VTK::Color::Dec\n\n"
        "uniform mediump sampler2DArray sphericalHarmonics;\n"
        "uniform vec3 parallelCameraDirection;\n"
        "uniform vec3 cameraPositionMC;\n"
        "uniform int shCameraParallel;\n"
        "vec3 decode(ivec3 texelIndex)\n"
        "{\n"
        "  vec3 texel = texelFetch(sphericalHarmonics, texelIndex, 0).rgb;\n"
        "  return texel * 2.0 - 1.0;\n"
        "}\n\n",
        false);
    }

    std::stringstream shStr;
    shStr << "//VTK::Color::Impl\n";

    if (this->Internals->SphericalHarmonicsDegree >= 1)
    {
      // Perspective rays vary between splat centers, even when the camera's
      // projection direction is unchanged. SH coefficients use model-space rays.
      shStr << "  vec3 cameraDirection = shCameraParallel != 0 ? parallelCameraDirection"
               " : normalize(vertexMC.xyz - cameraPositionMC);\n";
      shStr << "  vec3 sh1 = vec3(0);\n";

      if (this->UseInstancing())
      {
        shStr << "  ivec2 texelIndex = ivec2(pointId % " << this->Internals->MaxTextureSize
              << ", pointId / " << this->Internals->MaxTextureSize << ");\n";
      }
      else
      {
        shStr << "  ivec2 texelIndex = ivec2(gl_VertexID % " << this->Internals->MaxTextureSize
              << ", gl_VertexID / " << this->Internals->MaxTextureSize << ");\n";
      }

      shStr << "  sh1 -= 0.48860251 * decode(ivec3(texelIndex, 0)) * cameraDirection.y;\n";
      shStr << "  sh1 += 0.48860251 * decode(ivec3(texelIndex, 1)) * cameraDirection.z;\n";
      shStr << "  sh1 -= 0.48860251 * decode(ivec3(texelIndex, 2)) * cameraDirection.x;\n";
      shStr << "  vertexColorVSOutput.rgb += sh1;\n";
    }

    if (this->Internals->SphericalHarmonicsDegree >= 2)
    {
      shStr << "  float xx = cameraDirection.x * cameraDirection.x;\n";
      shStr << "  float yy = cameraDirection.y * cameraDirection.y;\n";
      shStr << "  float zz = cameraDirection.z * cameraDirection.z;\n";
      shStr << "  float xy = cameraDirection.x * cameraDirection.y;\n";
      shStr << "  float yz = cameraDirection.y * cameraDirection.z;\n";
      shStr << "  float xz = cameraDirection.x * cameraDirection.z;\n";
      shStr << "  vec3 sh2 = vec3(0);\n";
      shStr << "  sh2 += 1.092548430 * decode(ivec3(texelIndex, 3)) * xy;\n";
      shStr << "  sh2 -= 1.09254843 * decode(ivec3(texelIndex, 4)) * yz;\n";
      shStr << "  sh2 += 0.315391565 * decode(ivec3(texelIndex, 5)) * (3.0 * zz - 1.0);\n";
      shStr << "  sh2 -= 1.09254843 * decode(ivec3(texelIndex, 6)) * xz;\n";
      shStr << "  sh2 += 0.546274215 * decode(ivec3(texelIndex, 7)) * (xx - yy);\n";
      shStr << "  vertexColorVSOutput.rgb += sh2;\n";
    }

    if (this->Internals->SphericalHarmonicsDegree >= 3)
    {
      shStr << "  vec3 sh3 = vec3(0);\n";
      shStr
        << "  sh3 -= 0.59004358 * decode(ivec3(texelIndex, 8)) * cameraDirection.y * (3.0 * xx - "
           "yy);\n";
      shStr << "  sh3 += 2.890611442 * decode(ivec3(texelIndex, 9)) * xy * cameraDirection.z;\n";
      shStr
        << "  sh3 -= 0.45704579 * decode(ivec3(texelIndex, 10)) * cameraDirection.y * (4.0 * zz "
           "- xx - yy);\n";
      shStr
        << "  sh3 += 0.373176332 * decode(ivec3(texelIndex, 11)) * cameraDirection.z * (2.0 * zz "
           "- 3.0 * xx - 3.0 * yy);\n";
      shStr
        << "  sh3 -= 0.45704579 * decode(ivec3(texelIndex, 12)) * cameraDirection.x * (4.0 * zz "
           "- xx - yy);\n";
      shStr << "  sh3 += 1.445305721 * decode(ivec3(texelIndex, 13)) * cameraDirection.z * (xx - "
               "yy);\n";
      shStr
        << "  sh3 -= 0.59004358 * decode(ivec3(texelIndex, 14)) * cameraDirection.x * (xx - 3.0 "
           "* yy);\n";
      shStr << "  vertexColorVSOutput.rgb += sh3;\n";
    }

    // With spherical harmonics, we can have very small negative values resulting in blending
    // errors. The color needs to be clamped to positive values to avoid this.
    shStr << "  vertexColorVSOutput.rgb = max(vertexColorVSOutput.rgb, vec3(0.));\n";

    vtkShaderProgram::Substitute(VSSource, "//VTK::Color::Impl", shStr.str(), false);

    shaders[vtkShader::Vertex]->SetSource(VSSource);
  }

  if (!this->UsingPoints)
  {
    std::string FSSource = shaders[vtkShader::Fragment]->GetSource();

    if (this->Owner->GetSplatShaderCode() && strcmp(this->Owner->GetSplatShaderCode(), "") != 0)
    {
      vtkShaderProgram::Substitute(
        FSSource, "//VTK::Color::Impl", this->Owner->GetSplatShaderCode(), false);
    }
    else
    {
      vtkShaderProgram::Substitute(FSSource, "//VTK::Color::Impl",
        // compute the eye position and unit direction
        "//VTK::Color::Impl\n"
        "  float dist2 = dot(offsetVCVSOutput.xy,offsetVCVSOutput.xy);\n"
        "  float gaussian = exp(-0.5*dist2);\n"
        "  opacity = opacity*gaussian;",
        false);
    }
    shaders[vtkShader::Fragment]->SetSource(FSSource);
  }

  this->Superclass::ReplaceShaderColor(shaders, ren, actor);
  // std::cerr << shaders[vtkShader::Fragment]->GetSource() << endl;
}

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapperHelper::GetNeedToRebuildShaders(
  vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* actor)
{
  this->PrimitiveInfo[&cellBO].LastLightComplexity = primitiveInfo::NoLighting;

  vtkHardwareSelector* selector = ren->GetSelector();
  int picking = selector ? selector->GetCurrentPass() : -1;
  if (this->LastSelectionState != picking)
  {
    this->SelectionStateChanged.Modified();
    this->LastSelectionState = picking;
  }

  vtkMTimeType renderPassMTime = this->GetRenderPassStageMTime(actor, &cellBO);

  // has something changed that would require us to recreate the shader?
  // candidates are
  // property modified (representation interpolation and lighting)
  // input modified
  // light complexity changed
  if (cellBO.Program == nullptr || cellBO.ShaderSourceTime < this->GetMTime() ||
    cellBO.ShaderSourceTime < actor->GetMTime() ||
    cellBO.ShaderSourceTime < this->CurrentInput->GetMTime() ||
    cellBO.ShaderSourceTime < this->SelectionStateChanged ||
    cellBO.ShaderSourceTime < renderPassMTime)
  {
    return true;
  }

  return false;
}

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapperHelper::UseInstancing()
{
  auto* owner = vtkOpenGLPointGaussianMapper::SafeDownCast(this->Owner);
  return owner && owner->GetUseInstancing() && this->Owner->GetScaleFactor() != 0.0;
}

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapperHelper::UseKnownArrays()
{
  auto* owner = vtkOpenGLPointGaussianMapper::SafeDownCast(this->Owner);
  return owner && owner->GetUseKnownArrays();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::CacheSplatAttribute(
  const char* name, vtkDataArray* array, vtkRenderer* ren, int type)
{
  if (array && this->UseInstancing())
  {
    this->Internals->InstanceAttributes[name] = array;
    return;
  }
  this->VBOs->CacheDataArray(name, array, ren, type);
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::BuildInstanceTexture(vtkRenderer* ren)
{
  vtkLogScopeF(TRACE, "Gaussian instance texture build");
  auto* window = static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow());
  const vtkIdType count = this->CurrentInput->GetNumberOfPoints();
  const int maximum = vtkTextureObject::GetMaximumTextureSize(window);
  this->Internals->InstanceTextureWidth = static_cast<int>(std::min<vtkIdType>(count, maximum));
  if (!this->Internals->InstanceTextureWidth)
  {
    return;
  }
  const int width = this->Internals->InstanceTextureWidth;
  const vtkIdType height = (count - 1) / width + 1;
  if (height > maximum)
  {
    vtkErrorMacro("Too many Gaussian attributes for a 2D texture array.");
    this->Internals->InstanceTextureWidth = 0;
    return;
  }
  // RGBA layers contain positions, scales, WXYZ rotations, and colors. Missing
  // components are zero, except the homogeneous position and color alpha.
  const size_t layerSize = static_cast<size_t>(width) * height * 4;
  std::vector<float> packed(4 * layerSize, 0.f);
  const char* names[] = { "vertexMC", "radiusMC", "rotationMC", "scalarColor" };
  for (int layer = 0; layer < 4; ++layer)
  {
    const auto found = this->Internals->InstanceAttributes.find(names[layer]);
    if (found == this->Internals->InstanceAttributes.end())
    {
      continue;
    }
    auto* array = found->second.GetPointer();
    const int components = std::min(array->GetNumberOfComponents(), 4);
    for (vtkIdType id = 0; id < count; ++id)
    {
      auto* tuple = packed.data() + layer * layerSize + 4 * static_cast<size_t>(id);
      tuple[3] = 1.f;
      for (int c = 0; c < components; ++c)
      {
        tuple[c] = static_cast<float>(array->GetComponent(id, c) / (layer == 3 ? 255.0 : 1.0));
      }
    }
  }
  this->Internals->InstanceTexture->SetContext(window);
  if (!this->Internals->InstanceTexture->Create2DArrayFromRaw(
        width, static_cast<int>(height), 4, VTK_FLOAT, 4, packed.data()))
  {
    this->Internals->InstanceTextureWidth = 0;
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::UpdateInstanceOrder(vtkRenderer* ren)
{
  vtkLogScopeF(TRACE, "Gaussian instance ID upload");
  const auto& ids = this->Internals->SortedIds;
  auto* array = this->Internals->InstanceIds.GetPointer();
  array->SetNumberOfComponents(4);
  array->SetNumberOfTuples(static_cast<vtkIdType>(ids.size()));
  auto* bytes = array->GetPointer(0);
  for (size_t i = 0; i < ids.size(); ++i)
  {
    for (int c = 0; c < 4; ++c)
    {
      bytes[4 * i + c] = static_cast<unsigned char>(ids[i] >> (8 * c));
    }
  }
  array->Modified();
  // The other attributes are read from InstanceTexture. BuildAllVBOs frees VBOs
  // that are not cached again, so cache the unchanged colors, which it does not
  // upload again, along with the IDs.
  if (this->Internals->InstanceColors)
  {
    this->VBOs->CacheDataArray(
      "scalarColor", this->Internals->InstanceColors, ren, VTK_UNSIGNED_CHAR);
  }
  this->VBOs->CacheDataArray("pointIdMC", array, ren, VTK_UNSIGNED_CHAR);
  this->VBOs->BuildAllVBOs(ren);
  this->VBOBuildTime.Modified();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::ReplaceShaderPicking(
  std::map<vtkShader::Type, vtkShader*> shaders, vtkRenderer* ren, vtkActor* actor)
{
  this->Superclass::ReplaceShaderPicking(shaders, ren, actor);
  if (this->UseInstancing())
  {
    std::string source = shaders[vtkShader::Vertex]->GetSource();
    vtkShaderProgram::Substitute(
      source, "vertexIDVSOutput = gl_VertexID;", "vertexIDVSOutput = pointId;");
    shaders[vtkShader::Vertex]->SetSource(source);
    source = shaders[vtkShader::Fragment]->GetSource();
    // Cell picking needs the primitive's connectivity index, whereas point
    // picking above and attribute lookups use the original point ID.
    vtkShaderProgram::Substitute(source, "gl_PrimitiveID", "primitiveId");
    shaders[vtkShader::Fragment]->SetSource(source);
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::SortSplats(vtkRenderer* ren, vtkActor* actor)
{
  // Project world-space view depth onto model-space positions. Translation adds
  // the same depth to every point, so only the linear part of the actor matrix
  // matters. This also handles rotated and nonuniformly scaled actors.
  const double* view = ren->GetActiveCamera()->GetDirectionOfProjection();
  double direction[3] = { 0.0, 0.0, 0.0 };
  for (int j = 0; j < 3; ++j)
  {
    for (int i = 0; i < 3; ++i)
    {
      direction[j] -= view[i] * actor->GetMatrix()->GetElement(i, j);
    }
  }
  if (this->Internals->Sorted &&
    std::equal(direction, direction + 3, this->Internals->LastDirection))
  {
    return;
  }
  // Instanced draws consume point IDs in tuple order. Sort on the CPU and
  // upload only those IDs; static attributes are fetched by ID in the shader.
  if (this->UseInstancing() || !this->SortSplatsGPU(ren, direction))
  {
    this->SortSplatsCPU(direction);
  }
  if (this->UseInstancing())
  {
    this->UpdateInstanceOrder(ren);
  }
  std::copy(direction, direction + 3, this->Internals->LastDirection);
  this->Internals->Sorted = true;
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::SortSplatsCPU(const double direction[3])
{
  vtkLogScopeF(TRACE, "Gaussian CPU depth sort");
  auto& canonical = this->Internals->CanonicalPointIds;
  if (!this->Internals->CanonicalPointIdsValid)
  {
    canonical = this->Internals->PointIds;
    // Without Verts, PointIds are 0 to n - 1 and already in order.
    if (this->CurrentInput->GetVerts()->GetNumberOfCells())
    {
      std::sort(canonical.begin(), canonical.end());
    }
    this->Internals->CanonicalPointIdsValid = true;
  }
  auto& ids = this->Internals->SortedIds;
  ids = canonical;
  auto& scratch = this->Internals->SortScratch;
  scratch.resize(ids.size());
  auto& keys = this->Internals->DepthKeys;
  keys.resize(this->CurrentInput->GetNumberOfPoints());
  std::array<std::array<size_t, 256>, sizeof(std::uint64_t)> counts{};
  for (const auto id : ids)
  {
    double position[3];
    this->CurrentInput->GetPoint(id, position);
    double depth = vtkMath::Dot(direction, position);
    // Map IEEE double bits to unsigned keys with the same numerical order.
    // Keep full depth precision; signed zeros compare equal. Nonfinite NaNs go
    // last, with point ID breaking ties, instead of violating a sort comparator.
    depth = depth == 0.0 ? 0.0 : depth;
    std::uint64_t bits;
    static_assert(sizeof(bits) == sizeof(depth) && std::numeric_limits<double>::is_iec559,
      "Depth radix sorting requires IEEE 754 doubles.");
    std::memcpy(&bits, &depth, sizeof(bits));
    constexpr std::uint64_t sign = std::uint64_t{ 1 } << 63;
    const auto key = std::isnan(depth) ? std::numeric_limits<std::uint64_t>::max()
                                       : bits ^ ((bits & sign) ? ~std::uint64_t{ 0 } : sign);
    keys[id] = key;
    for (size_t byte = 0; byte < counts.size(); ++byte)
    {
      ++counts[byte][(key >> (8 * byte)) & 0xffu];
    }
  }
  // Stable least-significant-byte passes preserve ascending point IDs for equal
  // depths. Reuse the scratch storage and skip bytes shared by every key.
  for (size_t byte = 0; byte < counts.size(); ++byte)
  {
    auto& offsets = counts[byte];
    if (std::find(offsets.begin(), offsets.end(), ids.size()) != offsets.end())
    {
      continue;
    }
    size_t offset = 0;
    for (auto& count : offsets)
    {
      const auto size = count;
      count = offset;
      offset += size;
    }
    for (const auto id : ids)
    {
      scratch[offsets[(keys[id] >> (8 * byte)) & 0xffu]++] = id;
    }
    ids.swap(scratch);
  }
  if (!this->UseInstancing())
  {
    this->Primitives[PrimitivePoints].IBO->Upload(ids, vtkOpenGLBufferObject::ElementArrayBuffer);
  }
  this->Internals->GPUIndicesPadded = false;
}

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapperHelper::SortSplatsGPU(vtkRenderer* ren, const double direction[3])
{
#if VTK_MODULE_vtkglad_GLES3
  (void)ren;
  (void)direction;
  return false;
#else
  if (!vtkShader::IsComputeShaderSupported() || this->Internals->GPUSortFailed)
  {
    return false;
  }
  auto* cache = static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow())->GetShaderCache();
  constexpr unsigned int workgroupSize = 128;
  if (!this->Internals->SortPrograms[0])
  {
    const char* sources[] = { vtkPointGaussianBitonicSortLocalSortCS,
      vtkPointGaussianBitonicSortGlobalFlipCS, vtkPointGaussianBitonicSortGlobalDisperseCS,
      vtkPointGaussianBitonicSortLocalDisperseCS };
    for (int i = 0; i < 4; ++i)
    {
      std::string source = sources[i];
      vtkShaderProgram::Substitute(
        source, "//VTK::BitonicFunctions::Dec", vtkPointGaussianBitonicSortFunctions);
      vtkShaderProgram::Substitute(source, "//VTK::BitonicDefines::Dec",
        "#define KeyType float\n#define ValueType uint\n#define WorkgroupSize 128\n");
      vtkNew<vtkShader> shader;
      shader->SetType(vtkShader::Compute);
      shader->SetSource(source);
      this->Internals->SortPrograms[i] = vtkSmartPointer<vtkShaderProgram>::New();
      this->Internals->SortPrograms[i]->SetComputeShader(shader);
    }
    vtkNew<vtkShader> shader;
    shader->SetType(vtkShader::Compute);
    shader->SetSource(vtkPointGaussianComputeDepthCS);
    this->Internals->DepthProgram->SetComputeShader(shader);
  }
  // Compile before touching the index buffer, so the CPU path remains usable
  // if a driver cannot compile one of the compute programs.
  if (!cache->ReadyShaderProgram(this->Internals->DepthProgram))
  {
    this->Internals->GPUSortFailed = true;
    return false;
  }
  for (auto& program : this->Internals->SortPrograms)
  {
    if (!cache->ReadyShaderProgram(program))
    {
      this->Internals->GPUSortFailed = true;
      return false;
    }
  }
  const unsigned int count = static_cast<unsigned int>(this->Internals->PointIds.size());
  const unsigned int paddedCount = vtkMath::NearestPowerOfTwo(count);
  auto* positions = this->VBOs->GetVBO("vertexMC");
  GLint64 maxStorageSize;
  GLint maxGroups;
  glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &maxStorageSize);
  glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &maxGroups);
  if (positions->GetSize() > static_cast<size_t>(maxStorageSize) ||
    paddedCount * sizeof(float) > static_cast<size_t>(maxStorageSize) ||
    paddedCount / (workgroupSize * 2) > static_cast<unsigned int>(maxGroups))
  {
    return false;
  }
  auto* indices = this->Primitives[PrimitivePoints].IBO;
  if (!this->Internals->GPUIndicesPadded)
  {
    auto ids = this->Internals->PointIds;
    ids.resize(paddedCount, 0);
    indices->Upload(ids, vtkOpenGLBufferObject::ElementArrayBuffer);
    this->Internals->GPUIndicesPadded = true;
  }
  // A released buffer keeps its old size, so also allocate when it has no handle.
  auto* depths = this->Internals->DepthBuffer.GetPointer();
  if ((depths->GetHandle() == 0 || depths->GetSize() != paddedCount * sizeof(float)) &&
    !depths->Allocate(paddedCount * sizeof(float), vtkOpenGLBufferObject::ArrayBuffer,
      vtkOpenGLBufferObject::DynamicCopy))
  {
    return false;
  }
  double adjustedDirection[3] = { direction[0], direction[1], direction[2] };
  if (positions->GetCoordShiftAndScaleEnabled())
  {
    for (int i = 0; i < 3; ++i)
    {
      adjustedDirection[i] /= positions->GetScale()[i];
    }
  }
  auto* depthProgram = this->Internals->DepthProgram.GetPointer();
  cache->ReadyShaderProgram(depthProgram);
  depthProgram->SetUniform3f("viewDirection", adjustedDirection);
  depthProgram->SetUniformi("count", count);
  depthProgram->SetUniformi("paddedCount", paddedCount);
  auto unbindStorage = []()
  {
    for (int i = 0; i < 3; ++i)
    {
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
    }
  };
  // A failed bind leaves an earlier buffer bound, which the kernels would
  // then overwrite. Fall back to the CPU sort instead.
  if (!positions->BindShaderStorage(0) || !indices->BindShaderStorage(1) ||
    !depths->BindShaderStorage(2))
  {
    unbindStorage();
    return false;
  }
  glDispatchCompute(std::min((paddedCount + 31) / 32, static_cast<unsigned int>(maxGroups)), 1, 1);
  glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  depths->BindShaderStorage(0);
  const unsigned int groups = std::max(paddedCount / (workgroupSize * 2), 1u);
  auto dispatch = [&](int programIndex, unsigned int height)
  {
    auto* program = this->Internals->SortPrograms[programIndex].GetPointer();
    cache->ReadyShaderProgram(program);
    program->SetUniformi("count", paddedCount);
    if (programIndex == 1 || programIndex == 2)
    {
      program->SetUniformi("height", height);
    }
    glDispatchCompute(groups, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
  };
  dispatch(0, 0);
  for (unsigned int outer = workgroupSize * 2; outer < paddedCount; outer *= 2)
  {
    dispatch(1, outer);
    for (unsigned int inner = outer / 2; inner > workgroupSize; inner /= 2)
    {
      dispatch(2, inner);
    }
    dispatch(3, 0);
  }
  // The next consumer is an indexed draw, rather than another storage-buffer access.
  glMemoryBarrier(GL_ELEMENT_ARRAY_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
  unbindStorage();
  return true;
#endif
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::ReleaseGraphicsResources(vtkWindow* window)
{
  if (!this->ResourceCallback->IsReleasing())
  {
    this->ResourceCallback->Release();
    return;
  }
  if (auto* renderWindow = vtkOpenGLRenderWindow::SafeDownCast(window))
  {
    renderWindow->MakeCurrent();
    // Releasing a compute program unbinds the current GL program, even if that
    // compute program was unused. Keep the shader cache's binding state in sync.
    renderWindow->GetShaderCache()->ReleaseCurrentShader();
  }
  this->Internals->SphericalHarmonicsTexture->ReleaseGraphicsResources(window);
  this->Internals->InstanceTexture->ReleaseGraphicsResources(window);
  this->Internals->InstanceTextureWidth = 0;
  this->Internals->DepthBuffer->ReleaseGraphicsResources();
  this->Internals->DepthProgram->ReleaseGraphicsResources(window);
  for (auto& program : this->Internals->SortPrograms)
  {
    if (program)
    {
      program->ReleaseGraphicsResources(window);
    }
  }
  this->Internals->Sorted = false;
  this->Internals->GPUIndicesPadded = false;
  this->Internals->GPUSortFailed = false;
  this->Superclass::ReleaseGraphicsResources(window);
  this->Internals->InstanceAttributes.clear();
  this->Internals->InstanceColors = nullptr;
}

namespace
{
// Input tuples group all RGB coefficients of a degree for each Gaussian.
// The shader instead addresses one RGB texture layer per basis function:
// degree l, coefficient c uses layer l*l - 1 + c, so degree 1 uses layers 0-2,
// degree 2 uses 3-7, and degree 3 uses 8-14. Each layer holds one texel per
// Gaussian, filled row by row, so Gaussian id is at texel (id % width, id / width)
// and starts at byte 3 * id of its layer. layerSize is the byte size of one layer,
// 3 * width * height, and packed holds all layers back to back.
struct PackSphericalHarmonicsWorker
{
  template <typename ArrayT>
  void operator()(ArrayT* array, int degree, size_t layerSize, unsigned char* packed) const
  {
    const int coefficients = 2 * degree + 1;
    size_t id = 0;
    for (const auto tuple : vtk::DataArrayTupleRange(array))
    {
      for (int coefficient = 0; coefficient < coefficients; ++coefficient)
      {
        auto* target =
          packed + static_cast<size_t>(degree * degree - 1 + coefficient) * layerSize + 3 * id;
        for (int c = 0; c < 3; ++c)
        {
          target[c] = static_cast<unsigned char>(tuple[3 * coefficient + c]);
        }
      }
      ++id;
    }
  }
};
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::BuildSphericalHarmonics(vtkRenderer* ren)
{
  vtkPolyData* poly = this->CurrentInput;
  const vtkIdType splatCount = poly->GetNumberOfPoints();
  this->Internals->SphericalHarmonicsDegree = 0;
  if (splatCount == 0)
  {
    return;
  }

  auto* owner = vtkOpenGLPointGaussianMapper::SafeDownCast(this->Owner);
  if (!owner)
  {
    return;
  }
  const char* names[] = { this->UseKnownArrays() ? "sh_degree_1" : owner->GetSHDegree1Array(),
    this->UseKnownArrays() ? "sh_degree_2" : owner->GetSHDegree2Array(),
    this->UseKnownArrays() ? "sh_degree_3" : owner->GetSHDegree3Array() };
  vtkDataArray* arrays[3] = {};
  int layers = 0;
  for (int degree = 1; degree <= 3; ++degree)
  {
    auto* array = names[degree - 1] ? poly->GetPointData()->GetArray(names[degree - 1]) : nullptr;
    if (!array)
    {
      break;
    }
    // Accept any unsigned-char array layout, not only AOS vtkUnsignedCharArray.
    arrays[degree - 1] = array;
    if (array->GetDataType() != VTK_UNSIGNED_CHAR ||
      array->GetNumberOfComponents() != 3 * (2 * degree + 1) ||
      array->GetNumberOfTuples() != splatCount)
    {
      vtkWarningMacro("Invalid SH degree "
        << degree << " array: expected unsigned-char RGB coefficients with " << 3 * (2 * degree + 1)
        << " components and one tuple per point.");
      break;
    }
    this->Internals->SphericalHarmonicsDegree = degree;
    layers += 2 * degree + 1;
  }
  if (layers == 0)
  {
    return;
  }

  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &this->Internals->MaxTextureSize);
  if (splatCount >
    static_cast<vtkIdType>(this->Internals->MaxTextureSize) * this->Internals->MaxTextureSize)
  {
    vtkWarningMacro("Gaussians count is too high to support spherical harmonics on this GPU");
    this->Internals->SphericalHarmonicsDegree = 0;
    return;
  }
  const int width =
    static_cast<int>(std::min<vtkIdType>(splatCount, this->Internals->MaxTextureSize));
  this->Internals->MaxTextureSize = width;
  const int height = static_cast<int>((splatCount + width - 1) / width);
  const size_t layerSize = size_t{ 3 } * width * height;
  std::vector<unsigned char> packedData(layerSize * layers, 0);
  PackSphericalHarmonicsWorker worker;
  for (int degree = 1; degree <= this->Internals->SphericalHarmonicsDegree; ++degree)
  {
    auto* array = arrays[degree - 1];
    if (!vtkArrayDispatch::DispatchByValueType<vtkTypeList::Create<unsigned char>>::Execute(
          array, worker, degree, layerSize, packedData.data()))
    {
      worker(array, degree, layerSize, packedData.data());
    }
  }
  this->Internals->SphericalHarmonicsTexture->SetContext(
    static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow()));
  if (!this->Internals->SphericalHarmonicsTexture->Create2DArrayFromRaw(
        width, height, 3, VTK_UNSIGNED_CHAR, layers, packedData.data()))
  {
    // Without the texture, the shader would decode every coefficient as -1.
    vtkWarningMacro("Could not create the spherical harmonics texture; drawing base colors only.");
    this->Internals->SphericalHarmonicsDegree = 0;
  }
}

//------------------------------------------------------------------------------
vtkOpenGLPointGaussianMapperHelper::~vtkOpenGLPointGaussianMapperHelper()
{
  // Release with the owning context while Internals and the derived override
  // are still available. The base destructor runs after Internals is destroyed.
  this->ResourceCallback->Release();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::SetCameraShaderParameters(
  vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* actor)
{
  if (this->Internals->SphericalHarmonicsDegree > 0)
  {
    auto* camera = ren->GetActiveCamera();
    const bool parallel = camera->GetParallelProjection();
    const double* vector = parallel ? camera->GetDirectionOfProjection() : camera->GetPosition();
    // Directions have homogeneous component zero; positions include the actor's
    // translation through component one when transformed into model coordinates.
    double modelVector[4] = { vector[0], vector[1], vector[2], parallel ? 0.0 : 1.0 };
    vtkNew<vtkMatrix4x4> inverse;
    vtkMatrix4x4::Invert(actor->GetMatrix(), inverse);
    inverse->MultiplyPoint(modelVector, modelVector);
    cellBO.Program->SetUniformi("shCameraParallel", parallel);
    if (parallel)
    {
      vtkMath::Normalize(modelVector);
      cellBO.Program->SetUniform3f("parallelCameraDirection", modelVector);
    }
    else
    {
      cellBO.Program->SetUniform3f("cameraPositionMC", modelVector);
    }
  }
  if (this->UsingPoints)
  {
    this->Superclass::SetCameraShaderParameters(cellBO, ren, actor);
  }
  else
  {
    vtkShaderProgram* program = cellBO.Program;

    vtkOpenGLCamera* cam = (vtkOpenGLCamera*)(ren->GetActiveCamera());

    vtkMatrix4x4* wcdc;
    vtkMatrix4x4* wcvc;
    vtkMatrix3x3* norms;
    vtkMatrix4x4* vcdc;
    cam->GetKeyMatrices(ren, wcvc, norms, vcdc, wcdc);
    program->SetUniformMatrix("VCDCMatrix", vcdc);

    if (!actor->GetIsIdentity())
    {
      vtkMatrix4x4* mcwc;
      vtkMatrix3x3* anorms;
      ((vtkOpenGLActor*)actor)->GetKeyMatrices(mcwc, anorms);
      vtkMatrix4x4::Multiply4x4(mcwc, wcvc, this->TempMatrix4);
      program->SetUniformMatrix("MCVCMatrix", this->TempMatrix4);
    }
    else
    {
      program->SetUniformMatrix("MCVCMatrix", wcvc);
    }

    // add in uniforms for parallel and distance
    cellBO.Program->SetUniformi("cameraParallel", cam->GetParallelProjection());
  }
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::SetMapperShaderParameters(
  vtkOpenGLHelper& cellBO, vtkRenderer* ren, vtkActor* actor)
{
  if (this->Internals->SphericalHarmonicsDegree > 0)
  {
    this->Internals->SphericalHarmonicsTexture->Activate();
    cellBO.Program->SetUniformi(
      "sphericalHarmonics", this->Internals->SphericalHarmonicsTexture->GetTextureUnit());
  }
  if (this->UseInstancing())
  {
    this->Internals->InstanceTexture->Activate();
    cellBO.Program->SetUniformi(
      "splatAttributes", this->Internals->InstanceTexture->GetTextureUnit());
  }
  this->VBOs->SetInstancing(this->UseInstancing());
  if (!this->UsingPoints)
  {
    cellBO.Program->SetUniformf("boundScale", this->BoundScale);
    cellBO.Program->SetUniformf("scaleFactor", this->Owner->GetScaleFactor());
    cellBO.Program->SetUniform3f("lowpassMatrix", this->Owner->GetLowpassMatrix());
  }
  this->Superclass::SetMapperShaderParameters(cellBO, ren, actor);
}

namespace
{

template <typename PointDataIter, typename PointDataType>
PointDataType vtkOpenGLPointGaussianMapperHelperGetComponent(
  PointDataIter tuple, int nComponent, int component)
{
  // If this is a single component array, make sure we do not compute
  // a useless magnitude
  if (nComponent == 1)
  {
    component = 0;
  }

  // If we request a non-existing component, return the magnitude of the tuple
  PointDataType compVal = 0.0;
  if (component < 0 || component >= nComponent)
  {
    for (int iComp = 0; iComp < nComponent; iComp++)
    {
      PointDataType tmp = tuple[iComp];
      compVal += tmp * tmp;
    }
    compVal = sqrt(compVal);
  }
  else
  {
    compVal = tuple[component];
  }
  return compVal;
}

void vtkOpenGLPointGaussianMapperHelperComputeColor(unsigned char* rcolor, unsigned char* colors,
  int colorComponents, vtkIdType index, vtkDataArray* opacities, int opacitiesComponent,
  vtkOpenGLPointGaussianMapperHelper* self)
{
  unsigned char white[4] = { 255, 255, 255, 255 };

  // if there are no per point sizes and the default size is zero
  // then just render points, saving memory and speed
  unsigned char* colorPtr = colors ? (colors + index * colorComponents) : white;
  rcolor[0] = *(colorPtr++);
  rcolor[1] = *(colorPtr++);
  rcolor[2] = *(colorPtr++);

  if (opacities)
  {
    double opacity = vtkOpenGLPointGaussianMapperHelperGetComponent<double*, double>(
      opacities->GetTuple(index), opacities->GetNumberOfComponents(), opacitiesComponent);
    if (self->OpacityTable)
    {
      double tindex = (opacity - self->OpacityOffset) * self->OpacityScale;
      int itindex = static_cast<int>(tindex);
      if (itindex >= self->Owner->GetOpacityTableSize() - 1)
      {
        opacity = self->OpacityTable[self->Owner->GetOpacityTableSize() - 1];
      }
      else if (itindex < 0)
      {
        opacity = self->OpacityTable[0];
      }
      else
      {
        opacity = (1.0 - tindex + itindex) * self->OpacityTable[itindex] +
          (tindex - itindex) * self->OpacityTable[itindex + 1];
      }
    }
    rcolor[3] = static_cast<float>(opacity * 255.0);
  }
  else
  {
    rcolor[3] = (colorComponents == 4 ? *colorPtr : 255);
  }
}

void vtkOpenGLPointGaussianMapperHelperColors(vtkUnsignedCharArray* outColors, vtkIdType numPts,
  unsigned char* colors, int colorComponents, vtkDataArray* opacities, int opacitiesComponent,
  vtkOpenGLPointGaussianMapperHelper* self)
{
  unsigned char* vPtr = outColors->GetPointer(0);

  for (vtkIdType i = 0; i < numPts; i++)
  {
    vtkOpenGLPointGaussianMapperHelperComputeColor(
      vPtr, colors, colorComponents, i, opacities, opacitiesComponent, self);
    vPtr += 4;
  }
}

float vtkOpenGLPointGaussianMapperHelperGetRadius(
  double radius, vtkOpenGLPointGaussianMapperHelper* self)
{
  if (self->ScaleTable)
  {
    double tindex = (radius - self->ScaleOffset) * self->ScaleScale;
    int itindex = static_cast<int>(tindex);
    if (itindex >= self->Owner->GetScaleTableSize() - 1)
    {
      radius = self->ScaleTable[self->Owner->GetScaleTableSize() - 1];
    }
    else if (itindex < 0)
    {
      radius = self->ScaleTable[0];
    }
    else
    {
      radius = (1.0 - tindex + itindex) * self->ScaleTable[itindex] +
        (tindex - itindex) * self->ScaleTable[itindex + 1];
    }
  }

  return static_cast<float>(radius);
}

struct vtkOpenGLPointGaussianMapperHelperSizes
{
  template <typename TArray, typename PointDataType = vtk::GetAPIType<TArray>>
  void operator()(TArray* sizesArray, vtkFloatArray* scales, int nComponent, int component,
    vtkIdType numPts, vtkOpenGLPointGaussianMapperHelper* self)
  {
    float* it = scales->GetPointer(0);
    if (sizesArray)
    {
      auto sizes = vtk::DataArrayValueRange(sizesArray).begin();
      for (vtkIdType i = 0; i < numPts; i++)
      {
        PointDataType size =
          vtkOpenGLPointGaussianMapperHelperGetComponent<decltype(sizes), PointDataType>(
            sizes + (i * nComponent), nComponent, component);
        *(it++) = vtkOpenGLPointGaussianMapperHelperGetRadius(size, self);
      }
    }
    else
    {
      PointDataType size = 1.0;
      for (vtkIdType i = 0; i < numPts; i++)
      {
        *(it++) = vtkOpenGLPointGaussianMapperHelperGetRadius(size, self);
      }
    }
  }
};

} // anonymous namespace

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapperHelper::GetNeedToRebuildBufferObjects(
  vtkRenderer* vtkNotUsed(ren), vtkActor* act)
{
  if (this->VBOBuildTime < this->GetMTime() || this->VBOBuildTime < act->GetMTime() ||
    this->VBOBuildTime < this->CurrentInput->GetMTime() ||
    this->VBOBuildTime < this->Owner->GetMTime() ||
    (this->Owner->GetScalarOpacityFunction() &&
      this->VBOBuildTime < this->Owner->GetScalarOpacityFunction()->GetMTime()) ||
    (this->Owner->GetScaleFunction() &&
      this->VBOBuildTime < this->Owner->GetScaleFunction()->GetMTime()))
  {
    return true;
  }
  return false;
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::BuildBufferObjects(
  vtkRenderer* ren, vtkActor* vtkNotUsed(act))
{
  vtkPolyData* poly = this->CurrentInput;

  if (poly == nullptr)
  {
    return;
  }

  // set the triangle scale
  this->BoundScale = this->Owner->GetBoundScale();
  this->Internals->InstanceAttributes.clear();

  const char* scaleArray = this->UseKnownArrays() ? "scale" : this->Owner->GetScaleArray();
  const char* rotationArray = this->UseKnownArrays() ? "rotation" : this->Owner->GetRotationArray();
  // Known layouts carry opacity in the "color" alpha.
  const char* opacityArray = this->UseKnownArrays() ? nullptr : this->Owner->GetOpacityArray();
  // Ignore a selected array with fewer tuples than points instead of reading past its end.
  auto getPointArray = [this, poly](const char* role, const char* name) -> vtkDataArray*
  {
    vtkDataArray* array = name ? poly->GetPointData()->GetArray(name) : nullptr;
    if (array && array->GetNumberOfTuples() < poly->GetNumberOfPoints())
    {
      vtkWarningMacro("Ignoring " << role << " array '" << name << "': it has "
                                  << array->GetNumberOfTuples() << " tuples for "
                                  << poly->GetNumberOfPoints() << " points.");
      return nullptr;
    }
    return array;
  };
  vtkDataArray* scales = getPointArray("scale", scaleArray);

  this->UsingPoints = this->Owner->GetScaleFactor() == 0.0;

  // if we have an opacity array then get it and if we have
  // a ScalarOpacityFunction map the array through it
  vtkDataArray* opacities = getPointArray("opacity", opacityArray);

  // For vertex coloring, this sets this->Colors as side effect.
  // For texture map coloring, this sets ColorCoordinates
  // and ColorTextureMap as a side effect.
  // I moved this out of the conditional because it is fast.
  // Color arrays are cached. If nothing has changed,
  // then the scalars do not have to be regenerted.
  this->MapScalars(1.0);

  const vtkIdType numberOfPoints = poly->GetNumberOfPoints();
  int splatCount = numberOfPoints;
  this->Internals->PointIds.clear();
  auto* owner = vtkOpenGLPointGaussianMapper::SafeDownCast(this->Owner);
  const bool needsIds = this->UseInstancing() || (owner && owner->GetUseDepthSorting());
  if (needsIds && poly->GetVerts()->GetNumberOfCells())
  {
    vtkIdType count;
    const vtkIdType* ids;
    for (poly->GetVerts()->InitTraversal(); poly->GetVerts()->GetNextCell(count, ids);)
    {
      for (vtkIdType i = 0; i < count; ++i)
      {
        this->Internals->PointIds.push_back(static_cast<unsigned int>(ids[i]));
      }
    }
  }
  else if (needsIds)
  {
    this->Internals->PointIds.resize(numberOfPoints);
    std::iota(this->Internals->PointIds.begin(), this->Internals->PointIds.end(), 0);
  }
  this->Internals->CanonicalPointIds.clear();
  this->Internals->CanonicalPointIdsValid = false;
  this->Internals->Sorted = false;
  this->Internals->GPUIndicesPadded = false;
  if (poly->GetVerts()->GetNumberOfCells())
  {
    splatCount = poly->GetVerts()->GetNumberOfConnectivityIds();
  }

  this->CacheSplatAttribute("vertexMC", poly->GetPoints()->GetData(), ren, VTK_FLOAT);

  if (this->UseKnownArrays() || this->Owner->GetAnisotropic())
  {
    this->CacheSplatAttribute("radiusMC", scales, ren, VTK_FLOAT);
    this->CacheSplatAttribute(
      "rotationMC", getPointArray("rotation", rotationArray), ren, VTK_FLOAT);
  }
  else if (!this->UsingPoints)
  {
    vtkNew<vtkFloatArray> offsets;
    offsets->SetNumberOfComponents(1);
    offsets->SetNumberOfTuples(numberOfPoints);

    vtkOpenGLPointGaussianMapperHelperSizes worker;
    if (scales)
    {
      if (!vtkArrayDispatch::Dispatch::Execute(scales, worker, offsets,
            scales->GetNumberOfComponents(), this->Owner->GetScaleArrayComponent(),
            poly->GetPoints()->GetNumberOfPoints(), this))
      {
        worker(scales, offsets, scales->GetNumberOfComponents(),
          this->Owner->GetScaleArrayComponent(), poly->GetPoints()->GetNumberOfPoints(), this);
      }
    }
    else
    {
      worker.operator()<vtkDataArray>(
        nullptr, offsets, 0, 0, poly->GetPoints()->GetNumberOfPoints(), this);
    }
    this->CacheSplatAttribute("radiusMC", offsets, ren, VTK_FLOAT);
  }
  else
  {
    this->CacheSplatAttribute("radiusMC", nullptr, ren, VTK_FLOAT);
  }

  if (this->Colors)
  {
    vtkNew<vtkUnsignedCharArray> clrs;
    clrs->SetNumberOfComponents(4);
    clrs->SetNumberOfTuples(numberOfPoints);

    vtkOpenGLPointGaussianMapperHelperColors(clrs, poly->GetPoints()->GetNumberOfPoints(),
      this->Colors ? this->Colors->GetPointer(0) : nullptr,
      this->Colors ? this->Colors->GetNumberOfComponents() : 0, opacities,
      this->UseKnownArrays() ? 0 : this->Owner->GetOpacityArrayComponent(), this);
    this->CacheSplatAttribute("scalarColor", clrs, ren, VTK_UNSIGNED_CHAR);
  }

  if (this->UseInstancing())
  {
    this->BuildInstanceTexture(ren);
    auto colors = this->Internals->InstanceAttributes.find("scalarColor");
    this->Internals->InstanceColors =
      colors != this->Internals->InstanceAttributes.end() ? colors->second : nullptr;
    this->Internals->InstanceAttributes.clear();
    this->Internals->SortedIds = this->Internals->PointIds;
    this->UpdateInstanceOrder(ren);
  }
  else
  {
    this->Internals->InstanceColors = nullptr;
    this->VBOs->BuildAllVBOs(ren);
  }
  this->BuildSphericalHarmonics(ren);

  // reset all IBOs
  for (int i = PrimitiveStart; i < PrimitiveEnd; i++)
  {
    this->Primitives[i].IBO->IndexCount = 0;
  }

  if (this->UseInstancing())
  {
    // Instanced draws read point IDs from the "pointIdMC" VBO; only the count is needed.
    this->Primitives[PrimitivePoints].IBO->ReleaseGraphicsResources();
    this->Primitives[PrimitivePoints].IBO->IndexCount = this->Internals->PointIds.size();
  }
  else if (poly->GetVerts()->GetNumberOfCells() > 0)
  {
    this->Primitives[PrimitivePoints].IBO->CreatePointIndexBuffer(poly->GetVerts());
  }
  else
  {
    std::vector<unsigned int> verts(splatCount);
    std::iota(verts.begin(), verts.end(), 0);
    this->Primitives[PrimitivePoints].IBO->Upload(
      verts, vtkOpenGLIndexBufferObject::ElementArrayBuffer);
    this->Primitives[PrimitivePoints].IBO->IndexCount = splatCount;
  }

  this->VBOBuildTime.Modified();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::RenderPieceDraw(vtkRenderer* ren, vtkActor* actor)
{
  vtkLogScopeF(TRACE, "Gaussian draw including sort");
  const auto count = this->Primitives[PrimitivePoints].IBO->IndexCount;
  if (count == 0 || (this->UseInstancing() && !this->Internals->InstanceTextureWidth))
  {
    return;
  }
  auto* owner = vtkOpenGLPointGaussianMapper::SafeDownCast(this->Owner);
  auto* selector = ren->GetSelector();
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_CELLS &&
    (this->UseInstancing() ? this->Internals->SortedIds != this->Internals->PointIds
                           : this->Internals->Sorted))
  {
    // The superclass maps primitive indices to cells using the original Verts
    // connectivity. Restore that order so gl_InstanceID or gl_PrimitiveID
    // addresses this map, including polyvertex cells and repeated or sparse IDs.
    this->Internals->SortedIds = this->Internals->PointIds;
    if (this->UseInstancing())
    {
      this->UpdateInstanceOrder(ren);
    }
    else
    {
      this->Primitives[PrimitivePoints].IBO->Upload(
        this->Internals->PointIds, vtkOpenGLBufferObject::ElementArrayBuffer);
      this->Internals->GPUIndicesPadded = false;
    }
    this->Internals->Sorted = false;
  }
  if (owner && owner->GetUseDepthSorting() && !this->UsingPoints && !selector)
  {
    this->SortSplats(ren, actor);
  }
  this->UpdateShaders(this->Primitives[PrimitivePoints], ren, actor);
  if (this->UseInstancing())
  {
    this->Primitives[PrimitivePoints].VAO->Bind();
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, static_cast<GLsizei>(count));
  }
  else
  {
    this->Primitives[PrimitivePoints].IBO->Bind();
    glDrawRangeElements(GL_POINTS, 0,
      static_cast<GLuint>(this->VBOs->GetNumberOfTuples("vertexMC") - 1),
      static_cast<GLsizei>(count), GL_UNSIGNED_INT, nullptr);
    this->Primitives[PrimitivePoints].IBO->Release();
  }
  if (this->Internals->SphericalHarmonicsDegree > 0)
  {
    this->Internals->SphericalHarmonicsTexture->Deactivate();
  }
  if (this->UseInstancing())
  {
    this->Internals->InstanceTexture->Deactivate();
  }
}

namespace
{
// helper to get the state of picking
int getPickState(vtkRenderer* ren)
{
  vtkHardwareSelector* selector = ren->GetSelector();
  if (selector)
  {
    return selector->GetCurrentPass();
  }

  return vtkHardwareSelector::MIN_KNOWN_PASS - 1;
}
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapperHelper::GaussianRender(vtkRenderer* ren, vtkActor* actor)
{
  // GaussianRender bypasses the base RenderPiece, which normally registers this
  // callback. Register here so cleanup runs with the owning window's context.
  // Registering with a new window releases resources in the previous one, whose
  // PopContext does not restore this window's context on OSMesa and EGL.
  auto* renderWindow = static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow());
  if (!this->ResourceCallback->IsWindowRegistered(renderWindow))
  {
    this->ResourceCallback->RegisterGraphicsResources(renderWindow);
    renderWindow->MakeCurrent();
  }

  int picking = getPickState(ren);
  if (this->LastSelectionState != picking)
  {
    this->SelectionStateChanged.Modified();
    this->LastSelectionState = picking;
  }

  this->LastBoundBO = nullptr;
  this->CurrentInput = this->GetInput();

  this->UpdateBufferObjects(ren, actor);
  this->RenderPieceDraw(ren, actor);

  if (this->LastBoundBO)
  {
    this->LastBoundBO->VAO->Release();
  }
}

//------------------------------------------------------------------------------
vtkStandardNewMacro(vtkOpenGLPointGaussianMapper);

//------------------------------------------------------------------------------
vtkOpenGLPointGaussianMapper::vtkOpenGLPointGaussianMapper()
  : Internals(new vtkInternals)
{
  this->OpacityTable = nullptr;
  this->ScaleTable = nullptr;
  this->OpacityScale = 1.0;
  this->ScaleScale = 1.0;
  this->OpacityOffset = 0.0;
  this->ScaleOffset = 0.0;
}

vtkOpenGLPointGaussianMapper::~vtkOpenGLPointGaussianMapper()
{
  if (this->OpacityTable)
  {
    delete[] this->OpacityTable;
    this->OpacityTable = nullptr;
  }
  if (this->ScaleTable)
  {
    delete[] this->ScaleTable;
    this->ScaleTable = nullptr;
  }

  // clear old helpers carefully due to garbage collection loops
  for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
  {
    // these pointers may be set to nullptr by the garbage collector
    // since we are passing them in using ReportReferences
    if (*hiter)
    {
      (*hiter)->Delete();
    }
  }
  this->Helpers.clear();
}

vtkOverrideAttribute* vtkOpenGLPointGaussianMapper::CreateOverrideAttributes()
{
  auto* renderingBackendAttribute =
    vtkOverrideAttribute::CreateAttributeChain("RenderingBackend", "OpenGL", nullptr);
  return renderingBackendAttribute;
}

void vtkOpenGLPointGaussianMapper::ReportReferences(vtkGarbageCollector* collector)
{
  // Report references held by this object that may be in a loop.
  this->Superclass::ReportReferences(collector);

  // helpers is a vector
  for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
  {
    vtkGarbageCollectorReport(collector, *hiter, "vtkOpenGLPointGaussianMapperHelper");
  }
}

void vtkOpenGLPointGaussianMapper::Render(vtkRenderer* ren, vtkActor* actor)
{
  // Make sure that we have been properly initialized.
  if (ren->GetRenderWindow()->CheckAbortStatus())
  {
    return;
  }

  if (this->GetInputAlgorithm() == nullptr)
  {
    return;
  }

  if (!this->Static)
  {
    this->InvokeEvent(vtkCommand::StartEvent, nullptr);
    this->GetInputAlgorithm()->Update();
    this->InvokeEvent(vtkCommand::EndEvent, nullptr);
  }

  if (this->GetInputDataObject(0, 0) == nullptr)
  {
    vtkErrorMacro(<< "No input!");
    return;
  }

  // Tables map the manual arrays, which are ignored while UseKnownArrays is on.
  if (!this->UseKnownArrays && this->GetScaleFunction() && this->GetScaleArray())
  {
    if (this->ScaleTableUpdateTime < this->GetScaleFunction()->GetMTime() ||
      this->ScaleTableUpdateTime < this->GetMTime())
    {
      this->BuildScaleTable();
      this->ScaleTableUpdateTime.Modified();
    }
  }
  else
  {
    delete[] this->ScaleTable;
    this->ScaleTable = nullptr;
  }

  if (!this->UseKnownArrays && this->GetScalarOpacityFunction() && this->GetOpacityArray())
  {
    if (this->OpacityTableUpdateTime < this->GetScalarOpacityFunction()->GetMTime() ||
      this->OpacityTableUpdateTime < this->GetMTime())
    {
      this->BuildOpacityTable();
      this->OpacityTableUpdateTime.Modified();
    }
  }
  else
  {
    delete[] this->OpacityTable;
    this->OpacityTable = nullptr;
  }

  // the first step is to update the helpers if needed
  if (this->HelperUpdateTime < this->GetInputDataObject(0, 0)->GetMTime() ||
    this->HelperUpdateTime < this->GetInputAlgorithm()->GetMTime() ||
    this->HelperUpdateTime < this->GetMTime())
  {
    // clear old helpers
    const bool deletedHelpers = !this->Helpers.empty();
    for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
    {
      (*hiter)->Delete();
    }
    this->Helpers.clear();
    if (deletedHelpers)
    {
      // A deleted helper releases its resources in the window it was registered
      // with, which may be another window. OSMesa and EGL do not restore this
      // window's context in PopContext, so make it current again, as in
      // GaussianRender, before the GL state calls below.
      static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow())->MakeCurrent();
    }

    // Keep decoded PLY data across mapper changes, but discard cached leaves
    // that are no longer used by the input rebuilt below.
    for (auto& entry : this->Internals->DecodedInputs)
    {
      entry.second.Used = false;
    }

    // build new helpers
    vtkCompositeDataSet* input = vtkCompositeDataSet::SafeDownCast(this->GetInputDataObject(0, 0));

    if (input)
    {
      vtkSmartPointer<vtkDataObjectTreeIterator> iter =
        vtkSmartPointer<vtkDataObjectTreeIterator>::New();
      iter->SetDataSet(input);
      iter->SkipEmptyNodesOn();
      iter->VisitOnlyLeavesOn();
      for (iter->InitTraversal(); !iter->IsDoneWithTraversal(); iter->GoToNextItem())
      {
        unsigned int flatIndex = iter->GetCurrentFlatIndex();
        vtkDataObject* dso = iter->GetCurrentDataObject();
        vtkPolyData* pd = vtkPolyData::SafeDownCast(dso);

        if (!pd || !pd->GetPoints())
        {
          continue;
        }

        auto prepared = this->PrepareInput(pd);
        if (!prepared)
        {
          // PrepareInput reported the invalid arrays; draw the other leaves.
          continue;
        }
        vtkOpenGLPointGaussianMapperHelper* helper = this->CreateHelper();
        this->CopyMapperValuesToHelper(helper);
        helper->SetInputData(prepared);
        helper->FlatIndex = flatIndex;
        this->Helpers.push_back(helper);
      }
    }
    else
    {
      vtkPolyData* pd = vtkPolyData::SafeDownCast(this->GetInputDataObject(0, 0));
      // Invalid known arrays leave no helper. Still record the rebuild below so
      // the error is reported once, not on every render.
      vtkSmartPointer<vtkPolyData> prepared;
      if (pd && pd->GetPoints())
      {
        prepared = this->PrepareInput(pd);
      }
      if (prepared)
      {
        vtkOpenGLPointGaussianMapperHelper* helper = this->CreateHelper();
        this->CopyMapperValuesToHelper(helper);
        helper->SetInputData(prepared);
        this->Helpers.push_back(helper);
      }
    }

    for (auto iter = this->Internals->DecodedInputs.begin();
         iter != this->Internals->DecodedInputs.end();)
    {
      if (!iter->second.Used)
      {
        iter = this->Internals->DecodedInputs.erase(iter);
      }
      else
      {
        ++iter;
      }
    }
    this->HelperUpdateTime.Modified();
  }

  if (this->Emissive != 0 && !ren->GetSelector())
  {
    vtkOpenGLState* ostate = static_cast<vtkOpenGLRenderer*>(ren)->GetState();
    vtkOpenGLState::ScopedglBlendFuncSeparate bfsaver(ostate);
    ostate->vtkglDepthMask(GL_FALSE);
    ostate->vtkglBlendFunc(GL_SRC_ALPHA, GL_ONE); // additive for emissive sources
    this->RenderInternal(ren, actor);
  }
  else // intentional else due to scope
  {
    this->RenderInternal(ren, actor);
  }
}

// this could be made much faster for composite
// datasets that have lots of small blocks
// but for now we just want to add the functionality
void vtkOpenGLPointGaussianMapper::RenderInternal(vtkRenderer* ren, vtkActor* actor)
{
  // Set the PointSize
  vtkOpenGLRenderWindow* renWin = static_cast<vtkOpenGLRenderWindow*>(ren->GetRenderWindow());
  vtkOpenGLState* ostate = renWin->GetState();
  ostate->vtkglPointSize(actor->GetProperty()->GetPointSize());

  // render points for point picking in a special way
  vtkHardwareSelector* selector = ren->GetSelector();
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
  {
    static_cast<vtkOpenGLRenderer*>(ren)->GetState()->vtkglDepthMask(GL_FALSE);
  }

  if (selector)
  {
    selector->BeginRenderProp();
  }

  for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
  {
    // make sure the BOs are up to date
    vtkOpenGLPointGaussianMapperHelper* helper = *hiter;
    if (selector && selector->GetCurrentPass() == vtkHardwareSelector::COMPOSITE_INDEX_PASS)
    {
      selector->RenderCompositeIndex(helper->FlatIndex);
    }
    helper->GaussianRender(ren, actor);
  }

  // reset picking
  if (selector && selector->GetFieldAssociation() == vtkDataObject::FIELD_ASSOCIATION_POINTS)
  {
    static_cast<vtkOpenGLRenderer*>(ren)->GetState()->vtkglDepthMask(GL_TRUE);
  }
  if (selector)
  {
    selector->EndRenderProp();
  }

  this->UpdateProgress(1.0);
}

vtkOpenGLPointGaussianMapperHelper* vtkOpenGLPointGaussianMapper::CreateHelper()
{
  auto helper = vtkOpenGLPointGaussianMapperHelper::New();
  helper->Owner = this;
  return helper;
}

void vtkOpenGLPointGaussianMapper::CopyMapperValuesToHelper(
  vtkOpenGLPointGaussianMapperHelper* helper)
{
  helper->vtkPolyDataMapper::ShallowCopy(this);
  if (this->UseKnownArrays)
  {
    helper->SetScalarModeToUsePointFieldData();
    helper->SelectColorArray("color");
    helper->SetColorModeToDirectScalars();
    helper->ScalarVisibilityOn();
  }
  helper->OpacityTable = this->OpacityTable;
  helper->OpacityScale = this->OpacityScale;
  helper->OpacityOffset = this->OpacityOffset;
  helper->ScaleTable = this->ScaleTable;
  helper->ScaleScale = this->ScaleScale;
  helper->ScaleOffset = this->ScaleOffset;
  helper->Modified();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapper::ReleaseGraphicsResources(vtkWindow* win)
{
  for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
  {
    (*hiter)->ReleaseGraphicsResources(win);
  }

  this->Modified();
}

//------------------------------------------------------------------------------
bool vtkOpenGLPointGaussianMapper::HasTranslucentPolygonalGeometry()
{
  // emissive always needs to be opaque
  if (this->Emissive)
  {
    return false;
  }
  if (this->UseKnownArrays)
  {
    // Known colors or opacity logits need not be active scalars on the
    // original input. Their opacity and the Gaussian falloff need blending.
    return true;
  }
  return this->Superclass::HasTranslucentPolygonalGeometry();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapper::BuildScaleTable()
{
  double range[2];

  // if a piecewise function was provided, use it to map the opacities
  vtkPiecewiseFunction* pwf = this->GetScaleFunction();
  int tableSize = this->GetScaleTableSize();

  delete[] this->ScaleTable;
  this->ScaleTable = new float[tableSize + 1];
  if (pwf)
  {
    // build the interpolation table
    pwf->GetRange(range);
    pwf->GetTable(range[0], range[1], tableSize, this->ScaleTable);
    // duplicate the last value for bilinear interp edge case
    this->ScaleTable[tableSize] = this->ScaleTable[tableSize - 1];
    this->ScaleScale = (tableSize - 1.0) / (range[1] - range[0]);
    this->ScaleOffset = range[0];
  }
  this->Modified();
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapper::BuildOpacityTable()
{
  double range[2];

  // if a piecewise function was provided, use it to map the opacities
  vtkPiecewiseFunction* pwf = this->GetScalarOpacityFunction();
  int tableSize = this->GetOpacityTableSize();

  delete[] this->OpacityTable;
  this->OpacityTable = new float[tableSize + 1];
  if (pwf)
  {
    // build the interpolation table
    pwf->GetRange(range);
    pwf->GetTable(range[0], range[1], tableSize, this->OpacityTable);
    // duplicate the last value for bilinear interp edge case
    this->OpacityTable[tableSize] = this->OpacityTable[tableSize - 1];
    this->OpacityScale = (tableSize - 1.0) / (range[1] - range[0]);
    this->OpacityOffset = range[0];
  }
  this->Modified();
}

//------------------------------------------------------------------------------
int vtkOpenGLPointGaussianMapper::FillInputPortInformation(
  int vtkNotUsed(port), vtkInformation* info)
{
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkPolyData");
  info->Append(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkCompositeDataSet");
  return 1;
}

//------------------------------------------------------------------------------
vtkExecutive* vtkOpenGLPointGaussianMapper::CreateDefaultExecutive()
{
  return vtkCompositeDataPipeline::New();
}

//------------------------------------------------------------------------------
// Looks at each DataSet and finds the union of all the bounds
void vtkOpenGLPointGaussianMapper::ComputeBounds()
{
  vtkCompositeDataSet* input = vtkCompositeDataSet::SafeDownCast(this->GetInputDataObject(0, 0));

  // If we don't have hierarchical data, test to see if we have
  // plain old polydata. In this case, the bounds are simply
  // the bounds of the input polydata.
  if (!input)
  {
    this->Superclass::ComputeBounds();
    return;
  }

  vtkBoundingBox bbox;

  // for each data set build a vtkPolyDataMapper
  vtkCompositeDataIterator* iter = input->NewIterator();
  iter->GoToFirstItem();
  while (!iter->IsDoneWithTraversal())
  {
    vtkPolyData* pd = vtkPolyData::SafeDownCast(iter->GetCurrentDataObject());
    if (pd)
    {
      // Leaves without cells still draw every point, so use the point bounds,
      // as vtkPolyDataMapper does. 3DGS PLY files have no vertex cells.
      double bounds[6];
      if (pd->GetNumberOfCells())
      {
        pd->GetCellsBounds(bounds);
      }
      else
      {
        pd->GetBounds(bounds);
      }
      bbox.AddBounds(bounds);
    }
    iter->GoToNextItem();
  }
  iter->Delete();

  bbox.GetBounds(this->Bounds);
}

//------------------------------------------------------------------------------
vtkSmartPointer<vtkPolyData> vtkOpenGLPointGaussianMapper::PrepareInput(vtkPolyData* input)
{
  if (!this->UseKnownArrays)
  {
    return input;
  }
  const vtkIdType numberOfPoints = input->GetNumberOfPoints();
  vtkPointData* source = input->GetPointData();
  auto getArray = [&](const char* name, int components) -> vtkDataArray*
  {
    vtkDataArray* array = source->GetArray(name);
    if (!array || array->GetNumberOfComponents() != components ||
      array->GetNumberOfTuples() != numberOfPoints)
    {
      vtkErrorMacro("Known Gaussian input requires '" << name << "' with " << components
                                                      << " components and one tuple per point.");
      return nullptr;
    }
    return array;
  };
  // Raw PLY uses rot/f_dc/f_rest; decoded SPZ and SPLAT use rotation/color.
  // Detect each leaf independently so composite inputs may mix the two layouts.
  const bool raw =
    source->HasArray("rot") || source->HasArray("f_dc") || source->HasArray("f_rest");
  const vtkMTimeType inputTime = input->GetMTime();
  auto cached = this->Internals->DecodedInputs.find(input);
  if (cached != this->Internals->DecodedInputs.end())
  {
    // The weak pointer also prevents an expired input's cache from matching
    // a new dataset allocated at the same address.
    if (raw && cached->second.Input == input && cached->second.InputTime == inputTime)
    {
      cached->second.Used = true;
      return cached->second.Output;
    }
    this->Internals->DecodedInputs.erase(cached);
  }
  if (!raw)
  {
    auto* scales = getArray("scale", 3);
    auto* rotations = getArray("rotation", 4);
    auto* colors = getArray("color", 4);
    if (!scales || !rotations || !colors)
    {
      return nullptr;
    }
    if (colors->GetDataType() != VTK_UNSIGNED_CHAR)
    {
      vtkErrorMacro(
        "Decoded Gaussian input requires 'color' to contain unsigned-char RGBA values.");
      return nullptr;
    }
    return input;
  }
  auto* scales = getArray("scale", 3);
  auto* rotations = getArray("rot", 4);
  auto* opacities = getArray("opacity", 1);
  auto* dc = getArray("f_dc", 3);
  if (!scales || !rotations || !opacities || !dc)
  {
    return nullptr;
  }
  vtkDataArray* rest = source->GetArray("f_rest");
  if (rest &&
    (rest->GetNumberOfTuples() != numberOfPoints ||
      (rest->GetNumberOfComponents() != 9 && rest->GetNumberOfComponents() != 24 &&
        rest->GetNumberOfComponents() != 45)))
  {
    vtkErrorMacro("Raw Gaussian input requires 'f_rest' to have 9, 24, or 45 components and one "
                  "tuple per point.");
    return nullptr;
  }

  vtkNew<vtkPolyData> output;
  output->ShallowCopy(input);
  vtkPointData* target = output->GetPointData();
  // Use the same internal rotation name for both known layouts. Share tuple
  // storage through a separate array object so renaming does not alter the PLY.
  vtkSmartPointer<vtkDataArray> decodedRotations;
  decodedRotations.TakeReference(rotations->NewInstance());
  decodedRotations->ShallowCopy(rotations);
  decodedRotations->SetName("rotation");
  target->AddArray(decodedRotations);
  vtkNew<vtkFloatArray> decodedScales;
  decodedScales->SetName("scale");
  decodedScales->SetNumberOfComponents(3);
  decodedScales->SetNumberOfTuples(numberOfPoints);
  // Pack opacity into the color alpha, matching the decoded SPZ/SPLAT layout.
  vtkNew<vtkUnsignedCharArray> colors;
  colors->SetName("color");
  colors->SetNumberOfComponents(4);
  colors->SetNumberOfTuples(numberOfPoints);
  // The degree-zero, order-zero spherical harmonic is constant in every direction:
  // Y_0^0 = 1/sqrt(4*pi).
  const double SH0 = 1.0 / std::sqrt(4.0 * vtkMath::Pi());
  for (vtkIdType i = 0; i < numberOfPoints; ++i)
  {
    for (int component = 0; component < 3; ++component)
    {
      decodedScales->SetComponent(i, component, std::exp(scales->GetComponent(i, component)));
      // Convert the DC spherical harmonic (SH) coefficient to base RGB. Adding
      // 0.5 reverses the training color offset; clamp and scale to 8 bits.
      colors->SetComponent(
        i, component, 255.0 * std::clamp(0.5 + SH0 * dc->GetComponent(i, component), 0.0, 1.0));
    }
    // Opacity is stored as an unrestricted logit v. Apply sigmoid(v) = 1/(1+exp(-v))
    // to obtain the opacity in [0, 1] expected by the mapper (v = 0 gives opacity 0.5).
    const double value = opacities->GetComponent(i, 0);
    colors->SetComponent(i, 3, 255.0 * (1.0 / (1.0 + std::exp(-value))));
  }
  target->AddArray(decodedScales);
  target->SetScalars(colors);

  // Only raw PLY coefficients determine higher-order colors in this input mode.
  const int coefficientCount = rest ? rest->GetNumberOfComponents() / 3 : 0;
  for (int degree = 1; degree <= 3; ++degree)
  {
    const std::string name = "sh_degree_" + vtk::to_string(degree);
    target->RemoveArray(name.c_str());
    if (coefficientCount < degree * (degree + 2))
    {
      continue;
    }
    vtkNew<vtkUnsignedCharArray> array;
    array->SetName(name.c_str());
    const int coefficients = 2 * degree + 1;
    array->SetNumberOfComponents(3 * coefficients);
    array->SetNumberOfTuples(numberOfPoints);
    for (vtkIdType i = 0; i < numberOfPoints; ++i)
    {
      for (int coefficient = 0; coefficient < coefficients; ++coefficient)
      {
        for (int component = 0; component < 3; ++component)
        {
          // PLY groups coefficients by channel. Repack as RGB in increasing m,
          // encoding [-1, 1] in the mapper's unsigned-char representation.
          const double value =
            rest->GetComponent(i, degree * degree - 1 + coefficient + coefficientCount * component);
          array->SetComponent(
            i, 3 * coefficient + component, 127.5 * (std::clamp(value, -1.0, 1.0) + 1.0));
        }
      }
    }
    target->AddArray(array);
  }
  auto& decoded = this->Internals->DecodedInputs[input];
  decoded.Input = input;
  decoded.InputTime = inputTime;
  decoded.Output = output;
  decoded.Used = true;
  return output;
}

//------------------------------------------------------------------------------
void vtkOpenGLPointGaussianMapper::SetUseInstancing(bool value)
{
  if (this->UseInstancing != value)
  {
    this->UseInstancing = value;
    this->Modified();
  }
}

void vtkOpenGLPointGaussianMapper::ShallowCopy(vtkAbstractMapper* mapper)
{
  this->Superclass::ShallowCopy(mapper);
  if (auto* source = vtkOpenGLPointGaussianMapper::SafeDownCast(mapper))
  {
    this->SetUseKnownArrays(source->GetUseKnownArrays());
    this->SetUseInstancing(source->GetUseInstancing());
    this->SetUseDepthSorting(source->GetUseDepthSorting());
  }
}

void vtkOpenGLPointGaussianMapper::SetUseDepthSorting(bool value)
{
  if (this->UseDepthSorting != value)
  {
    this->UseDepthSorting = value;
    this->Modified();
  }
}

void vtkOpenGLPointGaussianMapper::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "UseKnownArrays: " << this->UseKnownArrays << "\n";
  os << indent << "UseInstancing: " << this->UseInstancing << "\n";
  os << indent << "UseDepthSorting: " << this->UseDepthSorting << "\n";
}

void vtkOpenGLPointGaussianMapper::ProcessSelectorPixelBuffers(
  vtkHardwareSelector* sel, std::vector<unsigned int>& pixeloffsets, vtkProp* prop)
{
  if (sel->GetCurrentPass() == vtkHardwareSelector::ACTOR_PASS)
  {
    this->PickPixels.clear();
    return;
  }

  if (PickPixels.empty() && !pixeloffsets.empty())
  {
    // preprocess the image to find matching pixels and
    // store them in a map of vectors based on flat index
    // this makes the block processing far faster as we just
    // loop over the pixels for our block
    unsigned char* compositedata =
      sel->GetRawPixelBuffer(vtkHardwareSelector::COMPOSITE_INDEX_PASS);

    if (!compositedata)
    {
      return;
    }

    int maxFlatIndex = 0;
    for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
    {
      maxFlatIndex = ((*hiter)->FlatIndex > maxFlatIndex) ? (*hiter)->FlatIndex : maxFlatIndex;
    }

    this->PickPixels.resize(maxFlatIndex + 1);

    for (auto pos : pixeloffsets)
    {
      int compval = compositedata[pos + 2];
      compval = compval << 8;
      compval |= compositedata[pos + 1];
      compval = compval << 8;
      compval |= compositedata[pos];
      // Composite selection encodes FlatIndex directly, without an ID offset.
      if (compval <= maxFlatIndex)
      {
        this->PickPixels[compval].push_back(pos);
      }
    }
  }

  // for each block update the image
  for (auto hiter = this->Helpers.begin(); hiter != this->Helpers.end(); ++hiter)
  {
    if (!this->PickPixels[(*hiter)->FlatIndex].empty())
    {
      (*hiter)->ProcessSelectorPixelBuffers(sel, this->PickPixels[(*hiter)->FlatIndex], prop);
    }
  }
}
VTK_ABI_NAMESPACE_END
