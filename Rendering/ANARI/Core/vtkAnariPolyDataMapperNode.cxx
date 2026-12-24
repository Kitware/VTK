// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkAnariPolyDataMapperNode.h"

#include "vtkAnariActorNode.h"
#include "vtkAnariDevice.h"
#include "vtkAnariPolyDataMapperInheritInterface.h"
#include "vtkAnariProfiling.h"
#include "vtkAnariSceneGraph.h"

#include "vtkActor.h"
#include "vtkCellData.h"
#include "vtkCommand.h"
#include "vtkDataArray.h"
#include "vtkDataSetSurfaceFilter.h"
#include "vtkFloatArray.h"
#include "vtkIdTypeArray.h"
#include "vtkImageData.h"
#include "vtkInformation.h"
#include "vtkMapper.h"
#include "vtkMatrix3x3.h"
#include "vtkMatrix4x4.h"
#include "vtkObjectFactory.h"
#include "vtkPiecewiseFunction.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkPolyDataMapper.h"
#include "vtkProperty.h"
#include "vtkRenderMaterialLibrary.h"
#include "vtkRenderer.h"
#include "vtkScalarsToColors.h"
#include "vtkSmartPointer.h"
#include "vtkStringFormatter.h"
#include "vtkTexture.h"
#include "vtkUnsignedCharArray.h"
#include "vtkWeakPointer.h"

#include <anari/anari_cpp.hpp>
#include <anari/anari_cpp/ext/std.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

struct AttributeArray
{
  vtkDataArray* Array = nullptr;
  bool IsCellArray = false;
  bool IsTimeVarying = true;
};
using AttributeArrayCollection = std::vector<AttributeArray>;

struct PolyDataMapperCallback : vtkCommand
{
  vtkTypeMacro(PolyDataMapperCallback, vtkCommand);

  static PolyDataMapperCallback* New() { return new PolyDataMapperCallback; }

  void Execute(vtkObject* vtkNotUsed(caller), unsigned long vtkNotUsed(eventId),
    void* vtkNotUsed(callData)) override
  {
    if (this->RendererNode)
    {
      this->RendererNode->InvalidateSceneStructure();
    }
  }

  vtkAnariSceneGraph* RendererNode{ nullptr };
};

static ANARIDataType ToAnariType(vtkDataArray* dataArray, bool convertDoubleToFloat)
{
  int numComps = dataArray->GetNumberOfComponents();

  if (dataArray->GetDataType() == VTK_FLOAT && numComps > 4)
  {
    if (numComps == 6)
      return ANARI_FLOAT32_MAT2x3;
    if (numComps == 9)
      return ANARI_FLOAT32_MAT3;
    if (numComps == 12)
      return ANARI_FLOAT32_MAT3x4;
    if (numComps == 16)
      return ANARI_FLOAT32_MAT4;
  }

  static const ANARIDataType formatConversionTable[][4] = { { ANARI_INT8, ANARI_INT8_VEC2,
                                                              ANARI_INT8_VEC3, ANARI_INT8_VEC4 },
    { ANARI_UINT8, ANARI_UINT8_VEC2, ANARI_UINT8_VEC3, ANARI_UINT8_VEC4 },
    { ANARI_INT16, ANARI_INT16_VEC2, ANARI_INT16_VEC3, ANARI_INT16_VEC4 },
    { ANARI_UINT16, ANARI_UINT16_VEC2, ANARI_UINT16_VEC3, ANARI_UINT16_VEC4 },
    { ANARI_INT32, ANARI_INT32_VEC2, ANARI_INT32_VEC3, ANARI_INT32_VEC4 },
    { ANARI_UINT32, ANARI_UINT32_VEC2, ANARI_UINT32_VEC3, ANARI_UINT32_VEC4 },
    { ANARI_INT64, ANARI_INT64_VEC2, ANARI_INT64_VEC3, ANARI_INT64_VEC4 },
    { ANARI_UINT64, ANARI_UINT64_VEC2, ANARI_UINT64_VEC3, ANARI_UINT64_VEC4 },
    { ANARI_FLOAT32, ANARI_FLOAT32_VEC2, ANARI_FLOAT32_VEC3, ANARI_FLOAT32_VEC4 },
    { ANARI_FLOAT64, ANARI_FLOAT64_VEC2, ANARI_FLOAT64_VEC3, ANARI_FLOAT64_VEC4 },
    { ANARI_UNKNOWN, ANARI_UNKNOWN, ANARI_UNKNOWN, ANARI_UNKNOWN } };

  int tableIndex = 0;
  switch (dataArray->GetDataType())
  {
    case VTK_CHAR:
      tableIndex = 1;
      break;
    case VTK_SIGNED_CHAR:
      tableIndex = 0;
      break;
    case VTK_UNSIGNED_CHAR:
      tableIndex = 1;
      break;
    case VTK_SHORT:
      tableIndex = 2;
      break;
    case VTK_UNSIGNED_SHORT:
      tableIndex = 3;
      break;
    case VTK_INT:
      tableIndex = 4;
      break;
    case VTK_UNSIGNED_INT:
      tableIndex = 5;
      break;
    case VTK_LONG:
      tableIndex = 6;
      break;
    case VTK_UNSIGNED_LONG:
      tableIndex = 7;
      break;
    case VTK_FLOAT:
      tableIndex = 8;
      break;
    case VTK_DOUBLE:
      tableIndex = (convertDoubleToFloat ? 8 : 9);
      break;
    case VTK_ID_TYPE:
      tableIndex = 6;
      break;
    default:
      tableIndex = 10;
      break;
  }

  ANARIDataType resultType;
  if (numComps > 4)
    resultType = ANARI_UNKNOWN;
  else
    resultType = formatConversionTable[tableIndex][numComps - 1];

  return resultType;
}

//============================================================================
class vtkAnariPolyDataMapperNodeInternals
{
public:
  vtkAnariPolyDataMapperNodeInternals(vtkAnariPolyDataMapperNode*);
  ~vtkAnariPolyDataMapperNodeInternals();

  /**
   * Create an ANARI surface based on edge visibility and representation type
   * (e.g., wireframe or points).
   */
  void RenderSurfaces(anari::Sampler, vtkActor*, vtkPolyData*, std::vector<vec3>&,
    std::vector<uint32_t>&, bool, double, double, vtkDataArray*, vtkPiecewiseFunction*,
    std::vector<vec2>&, std::vector<vec2>&, std::vector<vec4>&, AttributeArrayCollection&,
    vtkPolyDataMapperNode::vtkPDConnectivity& conn, int, const std::vector<unsigned int>&,
    vtkIdType);

  /**
   * Create an ANARI surface with a geometry consisting of individual spheres, each
   * of which can have its own radius.
   */
  anari::Surface RenderAsSpheres(anari::Sampler, vtkProperty*, vtkPolyData*, std::vector<vec3>&,
    std::vector<uint32_t>&, double, vtkDataArray*, vtkPiecewiseFunction*, std::vector<vec2>&,
    std::vector<vec2>&, std::vector<vec4>&, AttributeArrayCollection&, int);

  /**
   * Create an ANARI surface with a geometry consisting of individual cylinders, each
   * of which can have its own radius.
   */
  anari::Surface RenderAsCylinders(anari::Sampler, vtkProperty* property, vtkPolyData*,
    std::vector<vec3>&, std::vector<uint32_t>&, double, vtkDataArray*, vtkPiecewiseFunction*,
    std::vector<vec2>&, std::vector<vec2>&, std::vector<vec4>&, AttributeArrayCollection&, int);

  /**
   * Create an ANARI surface with a geometry consisting of curves, each
   * of which can have its own radius.
   */
  anari::Surface RenderAsCurves(anari::Sampler, vtkProperty* property, vtkPolyData*,
    std::vector<vec3>&, std::vector<uint32_t>&, double, vtkDataArray*, vtkPiecewiseFunction*,
    std::vector<vec2>&, std::vector<vec2>&, std::vector<vec4>&, AttributeArrayCollection&, int);

  /**
   * Create an ANARI surface with a geometry consisting of triangles.
   */
  anari::Surface RenderAsTriangles(anari::Sampler anariSampler, vtkProperty* property, vtkPolyData*,
    std::vector<vec3>&, std::vector<uint32_t>& indexArray, std::vector<vec3>& normals,
    std::vector<vec2>& textureCoords, std::vector<vec2>&, std::vector<vec4>&,
    AttributeArrayCollection&, int);

  /**
   * Set the attribute arrays on an ANARI geometry.
   * Starts from the first unused ANARI attribute (reservedAttribs),
   * such as index 1 when 0 is used for texcoords.
   * So make sure reservedAttribs matches the rest of the logic.
   */
  void SetAttributeArrays(AttributeArrayCollection& attributeArrays, anari::Geometry& anariGeometry,
    int reservedAttribs = 1);

  /**
   * Sets time metadata on an ANARI geometry.
   */
  void SetGeometryTime(anari::Geometry& anariGeometry);

  /**
   * Create an ANARI material from VTK properties
   */
  anari::Material MakeMaterial(vtkProperty*, float* df = nullptr, anari::Sampler sampler = nullptr,
    const char* colorStr = nullptr);

  /**
   * Create an ANARI material from a material library entry.
   * Returns nullptr if the material is not found in the library or the
   * library is not set on the renderer.
   */
  anari::Material MakeLibraryMaterial(vtkProperty*, float* color, const std::string& materialName);

  //@{
  /**
   * Utility methods for setting the material parameters.
   */
  void SetPhysicallyBasedMaterialParameters(
    anari::Material, vtkProperty*, float*, anari::Sampler, const char*);

  void SetMatteMaterialParameters(
    anari::Material, vtkProperty*, float*, anari::Sampler, const char*);
  //@}

  /**
   * Utility function to get the VTK texture from a named property.
   */
  vtkImageData* GetTextureMap(vtkProperty*, const char*);

  /**
   * Return the result of applying the VTK piecewise function to an input value.
   */
  float MapThroughPWF(double, vtkPiecewiseFunction*);

  /**
   * Converts a 2D VTK texture to a 2D ANARI sampler.
   */
  anari::Sampler VTKToAnariSampler(std::string, std::string, mat4 inTransform, vtkTexture*);

  /**
   * Extracts individual textures (occlusion, roughness, metallic) from the combined VTK
   * texture containing three RGB independent components corresponding to the occlusion,
   * roughness, and metallic values. textureIdx is used to indicate what texture to
   * extract where the occlusion texture index is 0, roughness texture index is 1, and the
   * metallic texture index is 2.
   */
  anari::Sampler ExtractORMFromVTK(std::string name, int textureIdx, std::string inAttribute,
    mat4 inTransform, vtkTexture* texture);

  /**
   * Utility function for applying a transform to VTK normals and placing in a container
   * for easy consumption by the ANARI API.
   */
  void VTKToAnariNormals(vtkDataArray*, std::vector<vec3>&, vtkMatrix3x3*);

  /**
   * Methods for setting/getting the ANARI library and device parameters
   */
  void SetAnariConfig(vtkAnariSceneGraph*);

  /**
   * Converts the given string to lowercase.
   */
  std::string StrToLower(std::string s);

  /**
   * Determine if the material implementation is physically based.
   */
  bool IsPhysicallyBased(const std::string& implName) const;

  /**
   * Keep a surface along with the cell of each of its primitives, which a
   * hardware selection reports. The cells are in \c reverse, one entry per
   * index of a primitive, and count from \c cellOffset.
   */
  void AddSurface(
    anari::Surface, const std::vector<unsigned int>& reverse, size_t stride, vtkIdType cellOffset);

  /**
   * Send surfaces to the renderer.
   */
  void RenderSurfaceModels();

  /**
   * Remove the cached surfaces.
   */
  void ClearSurfaces();

  /**
   * Reset the Id variables to 0.
   */
  void ResetIds();

  vtkAnariPolyDataMapperNode* Owner{ nullptr };
  std::shared_ptr<vtkAnariPolyDataMapperInheritInterface> InheritInterface = nullptr;
  vtkAnariSceneGraph* AnariRendererNode{ nullptr };

  std::vector<anari::Surface> Surfaces;
  std::vector<vtkAnariSceneGraph::SelectionInfo> SelectionInfos;

  // What a hardware selection reports for the surfaces of the dataset being rendered.
  vtkAnariSceneGraph::SelectionInfo DataSelectionInfo;

  double DataTimeStep = std::numeric_limits<double>::quiet_NaN();
  std::string ActorName;
  int TrianglesId = 0;
  int CylindersId = 0;
  int CurvesId = 0;
  int SpheresId = 0;
  bool DoubleToFloatEnabled = true;

  vtkSmartPointer<vtkAnariDevice> AnariDevice{ nullptr };

  // The actor outlives this node and the callback points back into the scene
  // graph, so the observer has to come off again.
  vtkWeakPointer<vtkActor> ObservedActor;
  unsigned long ActorObserverTag{ 0 };

private:
  static const std::set<std::string> PhysicallyBasedImpls;
};

//----------------------------------------------------------------------------
vtkAnariPolyDataMapperNodeInternals::vtkAnariPolyDataMapperNodeInternals(
  vtkAnariPolyDataMapperNode* owner)
  : Owner(owner)
{
}

//----------------------------------------------------------------------------
vtkAnariPolyDataMapperNodeInternals::~vtkAnariPolyDataMapperNodeInternals()
{
  if (this->ActorObserverTag != 0 && this->ObservedActor)
  {
    this->ObservedActor->RemoveObserver(this->ActorObserverTag);
    this->ActorObserverTag = 0;
  }

  this->ClearSurfaces();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::AddSurface(anari::Surface surface,
  const std::vector<unsigned int>& reverse, size_t stride, vtkIdType cellOffset)
{
  vtkAnariSceneGraph::SelectionInfo info = this->DataSelectionInfo;
  if (surface != nullptr && this->InheritInterface->GetBaseUpdateResponsibility().Indices)
  {
    info.CellOffset = cellOffset;
    const size_t numPrimitives = reverse.size() / stride;
    size_t first = 0;
    while (first < numPrimitives && reverse[first * stride] == first)
    {
      first++;
    }
    if (first < numPrimitives)
    {
      auto primitiveCells = std::make_shared<std::vector<unsigned int>>(numPrimitives);
      for (size_t i = 0; i < numPrimitives; i++)
      {
        (*primitiveCells)[i] = reverse[i * stride];
      }
      info.Cells = primitiveCells;
    }
  }
  this->Surfaces.emplace_back(surface);
  this->SelectionInfos.emplace_back(info);
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::RenderSurfaceModels()
{
  if (this->AnariRendererNode == nullptr)
  {
    return;
  }

  for (size_t i = 0; i < this->Surfaces.size(); i++)
  {
    this->AnariRendererNode->AddSurface(this->Surfaces[i], this->SelectionInfos[i]);
  }
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::ClearSurfaces()
{
  if (this->AnariRendererNode == nullptr)
  {
    return;
  }

  for (auto surface : this->Surfaces)
  {
    anari::release(this->AnariDevice->GetHandle(), surface);
  }
  this->Surfaces.clear();
  this->SelectionInfos.clear();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::ResetIds()
{
  TrianglesId = 0;
  CylindersId = 0;
  CurvesId = 0;
  SpheresId = 0;
}

//----------------------------------------------------------------------------
float vtkAnariPolyDataMapperNodeInternals::MapThroughPWF(
  double in, vtkPiecewiseFunction* scaleFunction)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::MapThroughPWF", vtkAnariProfiling::LIME);
  double out = in;

  if (scaleFunction != nullptr)
  {
    out = scaleFunction->GetValue(in);
  }

  return static_cast<float>(out);
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::VTKToAnariNormals(
  vtkDataArray* vtkNormals, std::vector<vec3>& vertexNormals, vtkMatrix3x3* matrix)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::VTKToAnariNormals", vtkAnariProfiling::LIME);
  const int numNormals = vtkNormals->GetNumberOfTuples();
  vertexNormals.resize(numNormals);
  double transformedNormal[3];

  for (int i = 0; i < numNormals; i++)
  {
    double* vtkNormal = vtkNormals->GetTuple(i);
    matrix->MultiplyPoint(vtkNormal, transformedNormal);
    vtkMath::Normalize(transformedNormal);
    vertexNormals[i] = { static_cast<float>(transformedNormal[0]),
      static_cast<float>(transformedNormal[1]), static_cast<float>(transformedNormal[2]) };
  }
}

//----------------------------------------------------------------------------
anari::Sampler vtkAnariPolyDataMapperNodeInternals::ExtractORMFromVTK(std::string name,
  const int textureIdx, std::string inAttribute, mat4 inTransform, vtkTexture* texture)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::ExtractORMFromVTK", vtkAnariProfiling::LIME);

  if (textureIdx < 0 || textureIdx > 2)
  {
    vtkWarningWithObjectMacro(
      this->Owner, << "Invalid texture index for ORM extraction: " << textureIdx);
    return nullptr;
  }

  if (texture == nullptr)
  {
    return nullptr;
  }

  // Update the texture to ensure the image data is current
  texture->Update();
  vtkImageData* imageData = texture->GetInput();

  if (imageData == nullptr)
  {
    return nullptr;
  }

  // VTK spec states that the ORM texture must be in linear color space.
  // If the texture is in sRGB color space, we cannot guarantee the correctness of the extracted
  // data, so we return null and skip the extraction.
  if (texture->GetUseSRGBColorSpace())
  {
    vtkWarningWithObjectMacro(
      this->Owner, << "ORM texture is in sRGB color space; cannot extract linear RGB channels.");
    return nullptr;
  }

  auto anariSampler = this->VTKToAnariSampler(name, inAttribute, inTransform, texture);

  if (anariSampler == nullptr)
  {
    return nullptr;
  }

  // Create a swizzle transform to extract the correct channel for the given texture index
  mat4 swizzleTransform = { vec4{ 0.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 0.0f },
    vec4{ 0.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 0.0f } };

  swizzleTransform[textureIdx][0] =
    1.f; // Set the appropriate channel to be copied to the red channel of the output sampler
  swizzleTransform[3][3] = 1.f; // Preserve the original alpha channel

  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSampler, "outTransform", swizzleTransform);
  anari::commitParameters(this->AnariDevice->GetHandle(), anariSampler);

  return anariSampler;
}

//----------------------------------------------------------------------------
// Overload to support converting vtkTexture to anari::Sampler
anari::Sampler vtkAnariPolyDataMapperNodeInternals::VTKToAnariSampler(
  std::string name, std::string inAttribute, mat4 inTransform, vtkTexture* texture)
{
  vtkAnariProfiling startProfiling(
    "VTKAPDMNInternals::VTKToAnariSampler(vtkTexture)", vtkAnariProfiling::LIME);

  if (texture == nullptr)
  {
    return nullptr;
  }

  // Update the texture to ensure the image data is current
  texture->Update();
  vtkImageData* imageData = texture->GetInput();
  if (imageData == nullptr)
  {
    return nullptr;
  }

  auto anariSampler = anari::newObject<anari::Sampler>(this->AnariDevice->GetHandle(), "image2D");
  std::string samplerName = this->ActorName + "_" + name;
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSampler, "name", ANARI_STRING, samplerName.c_str());
  anari::setParameter(this->AnariDevice->GetHandle(), anariSampler, "inAttribute", inAttribute);
  anari::setParameter(this->AnariDevice->GetHandle(), anariSampler, "inTransform", inTransform);
  std::string wrapMode = "clampToEdge";
  switch (texture->GetWrap())
  {
    case vtkTexture::Repeat:
      wrapMode = "repeat";
      break;
    case vtkTexture::MirroredRepeat:
      wrapMode = "mirrorRepeat";
      break;
    case vtkTexture::ClampToEdge:
    case vtkTexture::ClampToBorder:
    default:
      wrapMode = "clampToEdge";
      break;
  }
  anari::setParameter(this->AnariDevice->GetHandle(), anariSampler, "wrapMode1", wrapMode);
  anari::setParameter(this->AnariDevice->GetHandle(), anariSampler, "wrapMode2", wrapMode);
  anari::setParameter(this->AnariDevice->GetHandle(), anariSampler, "filter",
    texture->GetInterpolate() ? "linear" : "nearest");

  // Get the needed image data attributes
  const int* const imageSize = imageData->GetDimensions();
  const int xsize = imageSize[0];
  const int ysize = imageSize[1];

  if (xsize <= 0 || ysize <= 0)
  {
    vtkWarningWithObjectMacro(this->Owner, << "Invalid image data extent.");
    vtkWarningWithObjectMacro(
      this->Owner, << "[VTKToAnariSampler] Invalid image data extent: " << xsize << "x" << ysize);
    anari::release(this->AnariDevice->GetHandle(), anariSampler);
    return nullptr;
  }

  int scalarType = imageData->GetScalarType();
  int comps = imageData->GetNumberOfScalarComponents();

  switch (scalarType)
  {
    case VTK_UNSIGNED_CHAR:
    {
      anari::DataType anariColorFormats[4] = { ANARI_UFIXED8, ANARI_UFIXED8_VEC2,
        ANARI_UFIXED8_VEC3, ANARI_UFIXED8_VEC4 };

      anari::DataType anariLinearColorFormats[4] = { ANARI_UFIXED8_R_SRGB, ANARI_UFIXED8_RA_SRGB,
        ANARI_UFIXED8_RGB_SRGB, ANARI_UFIXED8_RGBA_SRGB };
      std::vector<uint8_t> charData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;
        uint8_t* imageDataPtr = (uint8_t*)imageData->GetScalarPointer(0, 0, 0);

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              charData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = charData.empty() ? imageData->GetScalarPointer() : charData.data();
      auto dataType = texture->GetUseSRGBColorSpace() ? anariLinearColorFormats[comps - 1]
                                                      : anariColorFormats[comps - 1];

      anari::setParameterArray2D(
        this->AnariDevice->GetHandle(), anariSampler, "image", dataType, appMemory, xsize, ysize);
      break;
    }
    case VTK_CHAR:
    case VTK_SIGNED_CHAR:
    {
      anari::DataType anariColorFormats[4] = { ANARI_FIXED8, ANARI_FIXED8_VEC2, ANARI_FIXED8_VEC3,
        ANARI_FIXED8_VEC4 };
      std::vector<int8_t> charData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;
        int8_t* imageDataPtr = (int8_t*)imageData->GetScalarPointer(0, 0, 0);

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              charData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = charData.empty() ? imageData->GetScalarPointer() : charData.data();
      auto dataType = anariColorFormats[comps - 1];

      anari::setParameterArray2D(
        this->AnariDevice->GetHandle(), anariSampler, "image", dataType, appMemory, xsize, ysize);
      break;
    }
    case VTK_FLOAT:
    {
      anari::DataType anariColorFormats[4] = { ANARI_FLOAT32, ANARI_FLOAT32_VEC2,
        ANARI_FLOAT32_VEC3, ANARI_FLOAT32_VEC4 };

      std::vector<float> floatData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        comps = 4;

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              floatData.emplace_back(imageData->GetScalarComponentAsFloat(j, i, 0, k));
            }
          }
        }
      }

      const auto* appMemory = floatData.empty() ? imageData->GetScalarPointer() : floatData.data();
      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], appMemory, xsize, ysize);
      break;
    }
    case VTK_UNSIGNED_SHORT:
    {
      anari::DataType anariColorFormats[4] = { ANARI_UFIXED16, ANARI_UFIXED16_VEC2,
        ANARI_UFIXED16_VEC3, ANARI_UFIXED16_VEC4 };

      std::vector<uint16_t> shortData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;

        uint16_t* imageDataPtr = reinterpret_cast<uint16_t*>(imageData->GetScalarPointer(0, 0, 0));

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              shortData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = shortData.empty() ? imageData->GetScalarPointer() : shortData.data();
      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], appMemory, xsize, ysize);
      break;
    }
    case VTK_SHORT:
    {
      anari::DataType anariColorFormats[4] = { ANARI_FIXED16, ANARI_FIXED16_VEC2,
        ANARI_FIXED16_VEC3, ANARI_FIXED16_VEC4 };

      std::vector<int16_t> shortData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;

        int16_t* imageDataPtr = reinterpret_cast<int16_t*>(imageData->GetScalarPointer(0, 0, 0));

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              shortData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = shortData.empty() ? imageData->GetScalarPointer() : shortData.data();
      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], appMemory, xsize, ysize);
      break;
    }
    case VTK_UNSIGNED_INT:
    {
      anari::DataType anariColorFormats[4] = { ANARI_UFIXED32, ANARI_UFIXED32_VEC2,
        ANARI_UFIXED32_VEC3, ANARI_UFIXED32_VEC4 };

      std::vector<uint32_t> intData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;

        uint32_t* imageDataPtr = reinterpret_cast<uint32_t*>(imageData->GetScalarPointer(0, 0, 0));

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              intData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = intData.empty() ? imageData->GetScalarPointer() : intData.data();
      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], appMemory, xsize, ysize);
      break;
    }
    case VTK_INT:
    {
      anari::DataType anariColorFormats[4] = { ANARI_FIXED32, ANARI_FIXED32_VEC2,
        ANARI_FIXED32_VEC3, ANARI_FIXED32_VEC4 };

      std::vector<int32_t> intData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        const int originalComps = comps;
        comps = 4;

        int32_t* imageDataPtr = reinterpret_cast<int32_t*>(imageData->GetScalarPointer(0, 0, 0));

        for (int i = 0; i < ysize; i++)
        {
          for (int j = 0; j < xsize; j++)
          {
            for (int k = 0; k < comps; k++)
            {
              intData.emplace_back(imageDataPtr[k]);
            }

            imageDataPtr += originalComps;
          }
        }
      }

      const auto* appMemory = intData.empty() ? imageData->GetScalarPointer() : intData.data();
      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], appMemory, xsize, ysize);
      break;
    }
    default: // All other types are converted to float
    {
      anari::DataType anariColorFormats[4] = { ANARI_FLOAT32, ANARI_FLOAT32_VEC2,
        ANARI_FLOAT32_VEC3, ANARI_FLOAT32_VEC4 };
      std::vector<float> floatData;

      if (comps > 4)
      {
        vtkWarningWithObjectMacro(
          this->Owner, << "Received image data with " << comps << " components. "
                       << "Image data with more than four components is not supported. "
                       << "Using only the first four components.");
        comps = 4;
      }

      for (int i = 0; i < ysize; i++)
      {
        for (int j = 0; j < xsize; j++)
        {
          for (int k = 0; k < comps; k++)
          {
            floatData.emplace_back(imageData->GetScalarComponentAsFloat(j, i, 0, k));
          }
        }
      }

      anari::setParameterArray2D(this->AnariDevice->GetHandle(), anariSampler, "image",
        anariColorFormats[comps - 1], floatData.data(), xsize, ysize);
    }
  }

  anari::commitParameters(this->AnariDevice->GetHandle(), anariSampler);
  return anariSampler;
}

//----------------------------------------------------------------------------
anari::Material vtkAnariPolyDataMapperNodeInternals::MakeMaterial(
  vtkProperty* property, float* color, anari::Sampler sampler, const char* colorStr)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::MakeMaterial", vtkAnariProfiling::LIME);

  std::string materialName = this->ActorName + "_material";
  anari::Material anariMaterial = nullptr;

  // Try to use a named material from the material library first
  const char* propMaterialName = property->GetMaterialName();
  if (propMaterialName && propMaterialName[0] != '\0')
  {
    anariMaterial = this->MakeLibraryMaterial(property, color, propMaterialName);
    if (anariMaterial != nullptr)
    {
      return anariMaterial;
    }
  }

  if (property->GetInterpolation() == VTK_PBR)
  {
    if (this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_PHYSICALLY_BASED)
    {
      anariMaterial =
        anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "physicallyBased");
      this->SetPhysicallyBasedMaterialParameters(anariMaterial, property, color, sampler, colorStr);
    }
    else
    {
      vtkWarningWithObjectMacro(this->Owner, << "ANARI back-end doesn't support Physically Based "
                                                "Materials (KHR_MATERIAL_PHYSICALLY_BASED).");

      if (this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_MATTE)
      {
        anariMaterial = anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "matte");
        this->SetMatteMaterialParameters(anariMaterial, property, color, sampler, colorStr);
      }
      else
      {
        vtkErrorWithObjectMacro(
          this->Owner, << "ANARI back-end doesn't support Matte Materials (KHR_MATERIAL_MATTE).");
      }
    }
  }
  else
  {
    if (this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_MATTE)
    {
      anariMaterial = anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "matte");
      this->SetMatteMaterialParameters(anariMaterial, property, color, sampler, colorStr);
    }
    else
    {
      vtkErrorWithObjectMacro(
        this->Owner, << "ANARI back-end doesn't support Matte Materials (KHR_MATERIAL_MATTE).");
    }
  }

  if (anariMaterial != nullptr)
  {
    anari::setParameter(
      this->AnariDevice->GetHandle(), anariMaterial, "name", ANARI_STRING, materialName.c_str());
    anari::commitParameters(this->AnariDevice->GetHandle(), anariMaterial);
  }

  return anariMaterial;
}

//----------------------------------------------------------------------------
anari::Material vtkAnariPolyDataMapperNodeInternals::MakeLibraryMaterial(
  vtkProperty* property, float* color, const std::string& materialName)
{
  vtkAnariProfiling startProfiling(
    "VTKAPDMNInternals::MakeLibraryMaterial", vtkAnariProfiling::LIME);

  if (!this->AnariRendererNode)
  {
    return nullptr;
  }

  vtkRenderer* renderer = this->AnariRendererNode->GetRenderer();
  vtkRenderMaterialLibrary* ml = vtkAnariSceneGraph::GetMaterialLibrary(renderer);
  if (!ml)
  {
    return nullptr;
  }

  std::set<std::string> matNames = ml->GetMaterialNames();
  if (matNames.find(materialName) == matNames.end() && materialName != "default")
  {
    return nullptr;
  }

  std::string implName = ml->LookupImplName(materialName);
  std::string anariMatName = this->ActorName + "_material";

  // Map OSPRay impl names to ANARI material types
  // "physicallyBased" and "matte" are the two ANARI KHR materials
  bool usePhysicallyBased = this->IsPhysicallyBased(implName);
  bool useMatte = (implName == "matte");

  anari::Material anariMaterial = nullptr;

  if (usePhysicallyBased && this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_PHYSICALLY_BASED)
  {
    anariMaterial =
      anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "physicallyBased");

    // Set base color - look for common base color variable names
    float baseColor[3] = { 1.0f, 1.0f, 1.0f };
    bool baseColorSet = false;
    for (const auto& varName : { "baseColor", "kd", "color", "attenuationColor" })
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, varName);
      if (vals.size() >= 3)
      {
        baseColor[0] = static_cast<float>(vals[0]);
        baseColor[1] = static_cast<float>(vals[1]);
        baseColor[2] = static_cast<float>(vals[2]);
        baseColorSet = true;
        break;
      }
    }
    if (!baseColorSet && color != nullptr)
    {
      baseColor[0] = color[0];
      baseColor[1] = color[1];
      baseColor[2] = color[2];
    }
    else if (!baseColorSet)
    {
      double* actorColor = property->GetColor();
      if (actorColor)
      {
        baseColor[0] = static_cast<float>(actorColor[0]);
        baseColor[1] = static_cast<float>(actorColor[1]);
        baseColor[2] = static_cast<float>(actorColor[2]);
      }
    }

    // Check for base color texture
    vtkTexture* baseColorTex = ml->GetTexture(materialName, "map_baseColor");
    if (!baseColorTex)
    {
      baseColorTex = ml->GetTexture(materialName, "map_kd");
    }
    if (baseColorTex)
    {
      mat4 identity = { vec4{ 1.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
        vec4{ 0.0f, 0.0f, 1.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 1.0f } };
      anari::Sampler sampler =
        this->VTKToAnariSampler(anariMatName + "_baseColor", "attribute0", identity, baseColorTex);
      if (sampler)
      {
        anari::setAndReleaseParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "baseColor", sampler);
        baseColorSet = true;
      }
    }
    if (!baseColorSet)
    {
      anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "baseColor", baseColor);
    }

    // metallic
    float metallic = 0.0f;
    if (implName == "metal" || implName == "alloy" || implName == "metallicPaint")
    {
      metallic = 1.0f; // these are inherently metallic materials
    }
    else
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "metallic");
      if (!vals.empty())
      {
        metallic = static_cast<float>(vals[0]);
      }
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "metallic", metallic);

    // roughness
    float roughness = 1.0f;
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "roughness");
      if (!vals.empty())
      {
        roughness = static_cast<float>(vals[0]);
      }
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "roughness", roughness);

    // roughness texture
    vtkTexture* roughnessTex = ml->GetTexture(materialName, "map_roughness");
    if (roughnessTex)
    {
      mat4 identity = { vec4{ 1.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
        vec4{ 0.0f, 0.0f, 1.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 1.0f } };
      anari::Sampler sampler =
        this->VTKToAnariSampler(anariMatName + "_roughness", "attribute0", identity, roughnessTex);
      if (sampler)
      {
        anari::setAndReleaseParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "roughness", sampler);
      }
    }

    // IOR (index of refraction)
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "ior");
      if (vals.empty())
      {
        vals = ml->GetDoubleShaderVariable(materialName, "eta");
      }
      if (!vals.empty())
      {
        anari::setParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "ior", static_cast<float>(vals[0]));
      }
    }

    // opacity
    float opacity = static_cast<float>(property->GetOpacity());
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "opacity");
      if (vals.empty())
      {
        vals = ml->GetDoubleShaderVariable(materialName, "d");
      }
      if (!vals.empty())
      {
        opacity = static_cast<float>(vals[0]);
      }
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "opacity", opacity);

    // specular color
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "specularColor");
      if (vals.empty())
      {
        vals = ml->GetDoubleShaderVariable(materialName, "ks");
      }
      if (vals.size() >= 3)
      {
        float specColor[3] = { static_cast<float>(vals[0]), static_cast<float>(vals[1]),
          static_cast<float>(vals[2]) };
        anari::setParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "specularColor", specColor);
      }
    }

    // specular
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "specular");
      if (!vals.empty())
      {
        anari::setParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "specular", static_cast<float>(vals[0]));
      }
    }

    // clearcoat (OSPRay "coat")
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, "coat");
      if (!vals.empty())
      {
        anari::setParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "clearcoat", static_cast<float>(vals[0]));
      }
      vals = ml->GetDoubleShaderVariable(materialName, "coatRoughness");
      if (!vals.empty())
      {
        anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "clearcoatRoughness",
          static_cast<float>(vals[0]));
      }
    }

    // emissive (for luminous material type)
    if (implName == "luminous")
    {
      auto colorVals = ml->GetDoubleShaderVariable(materialName, "color");
      if (colorVals.size() >= 3)
      {
        float intensityScale = 1.0f;
        auto intensityVals = ml->GetDoubleShaderVariable(materialName, "intensity");
        if (!intensityVals.empty())
        {
          intensityScale = static_cast<float>(intensityVals[0]);
        }
        float emissive[3] = { static_cast<float>(colorVals[0]) * intensityScale,
          static_cast<float>(colorVals[1]) * intensityScale,
          static_cast<float>(colorVals[2]) * intensityScale };
        anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "emissive", emissive);
      }
    }

    // normal texture
    vtkTexture* normalTex = ml->GetTexture(materialName, "map_normal");
    if (normalTex)
    {
      mat4 identity = { vec4{ 1.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
        vec4{ 0.0f, 0.0f, 1.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 1.0f } };
      anari::Sampler sampler =
        this->VTKToAnariSampler(anariMatName + "_normal", "attribute0", identity, normalTex);
      if (sampler)
      {
        anari::setAndReleaseParameter(
          this->AnariDevice->GetHandle(), anariMaterial, "normal", sampler);
      }
    }

    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "alphaMode", "blend");
  }
  else if ((useMatte || (!usePhysicallyBased && !useMatte)) &&
    this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_MATTE)
  {
    // Fallback to matte for unknown types or when physicallyBased not available
    anariMaterial = anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "matte");

    float matteColor[3] = { 0.0f, 0.0f, 0.0f };
    bool colorSet = false;
    for (const auto& varName : { "kd", "baseColor", "color" })
    {
      auto vals = ml->GetDoubleShaderVariable(materialName, varName);
      if (vals.size() >= 3)
      {
        matteColor[0] = static_cast<float>(vals[0]);
        matteColor[1] = static_cast<float>(vals[1]);
        matteColor[2] = static_cast<float>(vals[2]);
        colorSet = true;
        break;
      }
    }
    if (!colorSet && color != nullptr)
    {
      matteColor[0] = color[0];
      matteColor[1] = color[1];
      matteColor[2] = color[2];
    }
    else if (!colorSet)
    {
      double* actorColor = property->GetColor();
      if (actorColor)
      {
        matteColor[0] = static_cast<float>(actorColor[0]);
        matteColor[1] = static_cast<float>(actorColor[1]);
        matteColor[2] = static_cast<float>(actorColor[2]);
      }
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "color", matteColor);

    float opacity = static_cast<float>(property->GetOpacity());
    auto vals = ml->GetDoubleShaderVariable(materialName, "d");
    if (!vals.empty())
    {
      opacity = static_cast<float>(vals[0]);
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "opacity", opacity);
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "alphaMode", "blend");
  }
  else if (usePhysicallyBased &&
    !this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_PHYSICALLY_BASED)
  {
    vtkWarningWithObjectMacro(this->Owner, << "ANARI back-end doesn't support Physically Based "
                                              "Materials (KHR_MATERIAL_PHYSICALLY_BASED). "
                                              "Falling back to matte for material \""
                                           << materialName << "\".");
    if (this->AnariDevice->GetExtensions().ANARI_KHR_MATERIAL_MATTE)
    {
      anariMaterial = anari::newObject<anari::Material>(this->AnariDevice->GetHandle(), "matte");
      this->SetMatteMaterialParameters(anariMaterial, property, color, nullptr, nullptr);
    }
  }

  if (anariMaterial != nullptr)
  {
    anari::setParameter(
      this->AnariDevice->GetHandle(), anariMaterial, "name", ANARI_STRING, anariMatName.c_str());
    anari::commitParameters(this->AnariDevice->GetHandle(), anariMaterial);
  }

  return anariMaterial;
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::SetPhysicallyBasedMaterialParameters(
  anari::Material anariMaterial, vtkProperty* vtkProperty, float* color,
  anari::Sampler baseColorSampler, const char* colorStr)
{
  mat4 inTransform = { vec4{ 1.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
    vec4{ 0.0f, 0.0f, 1.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 1.0f } };

  if (baseColorSampler != nullptr)
  {
    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), anariMaterial, "baseColor", baseColorSampler);
  }
  else if (colorStr != nullptr)
  {
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "baseColor", colorStr);
  }
  else
  {
    // base color
    float materialColor[3] = { 1.0f, 1.0f, 1.0f };

    if (color != nullptr)
    {
      for (int i = 0; i < 3; i++)
      {
        materialColor[i] = color[i];
      }
    }
    else
    {
      double* actorColor = vtkProperty->GetColor();

      if (actorColor != nullptr)
      {
        for (int i = 0; i < 3; i++)
        {
          materialColor[i] = static_cast<float>(actorColor[i]);
        }
      }
    }

    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "baseColor", materialColor);
  }

  // opacity
  const float opacity = static_cast<float>(vtkProperty->GetOpacity());
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "opacity", opacity);

  vtkTexture* ormTexture = vtkProperty->GetTexture("materialTex");

  // metalness
  const float metallic = static_cast<float>(vtkProperty->GetMetallic());

  if (ormTexture)
  {
    auto metallicSampler =
      this->ExtractORMFromVTK("metallicTex", 2, "attribute0", inTransform, ormTexture);

    if (metallicSampler != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "metallic", metallicSampler);
    }
    else
    {
      vtkWarningWithObjectMacro(
        this->Owner, << "Failed to extract metallic texture from the provided "
                        "ORM texture. Using metallic value from vtkProperty instead.");
      anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "metallic", metallic);
    }
  }
  else
  {
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "metallic", metallic);
  }

  // roughness
  const float roughness = static_cast<float>(vtkProperty->GetRoughness());

  if (ormTexture)
  {
    auto roughnessSampler =
      this->ExtractORMFromVTK("roughnessTex", 1, "attribute0", inTransform, ormTexture);

    if (roughnessSampler != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "roughness", roughnessSampler);
    }
    else
    {
      vtkWarningWithObjectMacro(
        this->Owner, << "Failed to extract roughness texture from the provided "
                        "ORM texture. Using roughness value from vtkProperty instead.");
      anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "roughness", roughness);
    }
  }
  else
  {
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "roughness", roughness);
  }

  // normal map for the base layer
  vtkTexture* normalTexture = vtkProperty->GetTexture("normalTex");

  if (normalTexture)
  {
    auto normalSampler =
      this->VTKToAnariSampler("normalTex", "attribute0", inTransform, normalTexture);

    if (normalTexture != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "normal", normalSampler);
    }
  }

  // emissive
  vtkTexture* emissiveTexture = vtkProperty->GetTexture("emissiveTex");

  if (emissiveTexture)
  {
    auto emissiveSampler =
      this->VTKToAnariSampler("emissiveTex", "attribute0", inTransform, emissiveTexture);

    if (emissiveSampler != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "emissive", emissiveSampler);
    }
  }

  // occlusion map
  if (ormTexture)
  {
    auto occlusionSampler =
      this->ExtractORMFromVTK("occlusionTex", 0, "attribute0", inTransform, ormTexture);

    if (occlusionSampler != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "occlusion", occlusionSampler);
    }
    else
    {
      vtkWarningWithObjectMacro(
        this->Owner, << "Failed to extract occlusion texture from the provided "
                        "ORM texture. Skipping occlusion map for this material.");
    }
  }

  // strength of the specular reflection
  const float specular = static_cast<float>(vtkProperty->GetSpecular());
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "specular", specular);

  // color of the specular reflection at normal incidence
  double specularColor[3];
  vtkProperty->GetSpecularColor(specularColor);

  vec3 specularColorf = { static_cast<float>(specularColor[0]),
    static_cast<float>(specularColor[1]), static_cast<float>(specularColor[2]) };
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariMaterial, "specularColor", specularColorf);

  // strength of the clearcoat layer
  const float coatStrength = static_cast<float>(vtkProperty->GetCoatStrength());
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "clearcoat", coatStrength);

  // roughness of the clearcoat layer
  const float coatRoughness = static_cast<float>(vtkProperty->GetCoatRoughness());
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariMaterial, "clearcoatRoughness", coatRoughness);

  // normal map for the clearcoat layer
  vtkTexture* coatNormalTexture = vtkProperty->GetTexture("coatNormalTex");

  if (coatNormalTexture)
  {
    auto coatNormalSampler =
      this->VTKToAnariSampler("coatNormalTex", "attribute0", inTransform, coatNormalTexture);

    if (coatNormalSampler != nullptr)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariMaterial, "clearcoatNormal", coatNormalSampler);
    }
    else
    {
      vtkWarningWithObjectMacro(
        this->Owner, << "Failed to convert coat normal texture to an ANARI sampler. "
                        "Skipping clearcoat normal map for this material.");
    }
  }

  // index of refraction
  const float ior = static_cast<float>(vtkProperty->GetBaseIOR());
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "ior", ior);

  // Control cut-out transparency
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "alphaMode", "blend");
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::SetMatteMaterialParameters(anari::Material anariMaterial,
  vtkProperty* vtkProperty, float* color, anari::Sampler sampler, const char* colorStr)
{
  if (sampler != nullptr)
  {
    anari::setAndReleaseParameter(this->AnariDevice->GetHandle(), anariMaterial, "color", sampler);
  }
  else if (colorStr != nullptr)
  {
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "color", colorStr);
  }
  else
  {
    float materialColor[3] = { 0.0f, 0.0f, 0.0f };
    if (color != nullptr)
    {
      for (int i = 0; i < 3; i++)
      {
        materialColor[i] = color[i];
      }
    }
    else
    {
      double* actorColor = vtkProperty->GetDiffuseColor();

      if (actorColor != nullptr)
      {
        for (int i = 0; i < 3; i++)
        {
          materialColor[i] = static_cast<float>(actorColor[i]);
        }
      }
    }
    anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "color", materialColor);
  }

  // opacity
  const float opacity = static_cast<float>(vtkProperty->GetOpacity());
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "opacity", opacity);
  anari::setParameter(this->AnariDevice->GetHandle(), anariMaterial, "alphaMode", "blend");
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::SetAnariConfig(vtkAnariSceneGraph* anariRendererNode)
{
  this->AnariRendererNode = anariRendererNode;
  this->AnariDevice = anariRendererNode->GetDevice();
  // this->SetInheritInterface(nullptr);
}

//----------------------------------------------------------------------------
const std::set<std::string> vtkAnariPolyDataMapperNodeInternals::PhysicallyBasedImpls = {
  "principled", "obj", "glass", "thinGlass", "metal", "alloy", "metallicPaint", "carPaint",
  "luminous"
};

//----------------------------------------------------------------------------
std::string vtkAnariPolyDataMapperNodeInternals::StrToLower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });

  return s;
}

//----------------------------------------------------------------------------
bool vtkAnariPolyDataMapperNodeInternals::IsPhysicallyBased(const std::string& implName) const
{
  return vtkAnariPolyDataMapperNodeInternals::PhysicallyBasedImpls.find(implName) !=
    vtkAnariPolyDataMapperNodeInternals::PhysicallyBasedImpls.end();
}

//----------------------------------------------------------------------------
vtkImageData* vtkAnariPolyDataMapperNodeInternals::GetTextureMap(
  vtkProperty* property, const char* name)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::GetTextureMap", vtkAnariProfiling::LIME);
  vtkTexture* texture = property->GetTexture(name);

  if (texture)
  {
    texture->Update();
    return texture->GetInput();
  }

  return nullptr;
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::RenderSurfaces(anari::Sampler anariSampler,
  vtkActor* actor, vtkPolyData* poly, std::vector<vec3>& vertices,
  std::vector<uint32_t>& indexArray, bool isTriangleIndex, double pointSize, double lineWidth,
  vtkDataArray* scaleArray, vtkPiecewiseFunction* scaleFunction, std::vector<vec2>& textureCoords,
  std::vector<vec2>& pointValueTextureCoords, std::vector<vec4>& pointColors,
  AttributeArrayCollection& attributeArrays, vtkPolyDataMapperNode::vtkPDConnectivity& conn,
  int cellFlag, const std::vector<unsigned int>& reverse, vtkIdType cellOffset)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::RenderSurfaces", vtkAnariProfiling::LIME);
  vtkProperty* property = actor->GetProperty();

  int connRepresentation = this->InheritInterface->GetSurfaceRepresentation(property);

  switch (connRepresentation)
  {
    case VTK_POINTS:
    {
      anari::Surface anariSurface = nullptr;

      if (this->AnariDevice->GetExtensions().ANARI_KHR_GEOMETRY_SPHERE)
      {
        anariSurface = this->RenderAsSpheres(anariSampler, property, poly, vertices, indexArray,
          pointSize, scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors,
          attributeArrays, cellFlag);
      }

      if (anariSurface != nullptr)
      {
        this->AddSurface(anariSurface, reverse, 1, cellOffset);
      }
      break;
    }
    case VTK_WIREFRAME:
    {
      anari::Surface anariSurface = nullptr;
      size_t stride = 1;

      if (this->AnariDevice->GetExtensions().ANARI_KHR_GEOMETRY_CYLINDER)
      {
        anariSurface = this->RenderAsCylinders(anariSampler, property, poly, vertices, indexArray,
          lineWidth, scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors,
          attributeArrays, cellFlag);
        stride = 2;
      }
      else if (this->AnariDevice->GetExtensions().ANARI_KHR_GEOMETRY_CURVE)
      {
        anariSurface = this->RenderAsCurves(anariSampler, property, poly, vertices, indexArray,
          lineWidth, scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors,
          attributeArrays, cellFlag);
      }

      if (anariSurface != nullptr)
      {
        this->AddSurface(anariSurface, reverse, stride, cellOffset);
      }
      break;
    }
    default:
    {
      double originalColor[3];
      property->GetColor(originalColor);

      if (property->GetEdgeVisibility())
      {
        // Edge material
        double edgeColor[3];
        property->GetEdgeColor(edgeColor);
        property->SetColor(edgeColor);
        const double edgeWidth = property->GetEdgeWidth();
        const auto useLineWidthForEdgeThickness = property->GetUseLineWidthForEdgeThickness();

        std::vector<vec2> edgeTextureCoords;
        std::vector<vec2> edgePointValueTextureCoords;
        std::vector<vec4> edgePointColors;

        auto anariSurface = this->RenderAsCylinders(nullptr, property, poly, vertices,
          isTriangleIndex ? conn.triangle_index : conn.strip_index,
          useLineWidthForEdgeThickness ? lineWidth : edgeWidth, scaleArray, scaleFunction,
          edgeTextureCoords, edgePointValueTextureCoords, edgePointColors, attributeArrays,
          cellFlag);

        if (anariSurface != nullptr)
        {
          this->AddSurface(anariSurface,
            isTriangleIndex ? conn.triangle_reverse : conn.strip_reverse, 2, cellOffset);
        }
      }

      std::vector<vec3> vertexNormals;

      if (property->GetInterpolation() != VTK_FLAT)
      {
        vtkDataArray* vtkNormals = poly->GetPointData()->GetNormals();

        if (vtkNormals)
        {
          vtkNew<vtkMatrix4x4> vtkMat4;
          actor->GetMatrix(vtkMat4);
          vtkNew<vtkMatrix3x3> vtkMat3;

          for (int i = 0; i < 3; i++)
          {
            for (int j = 0; j < 3; j++)
            {
              vtkMat3->SetElement(i, j, vtkMat4->GetElement(i, j));
            }
          }
          // https://paroj.github.io/gltut/Illumination/Tut09%20Normal%20Transformation.html
          vtkMat3->Invert();
          vtkMat3->Transpose();
          this->VTKToAnariNormals(vtkNormals, vertexNormals, vtkMat3);
        }
      }

      property->SetColor(originalColor);

      auto anariSurface =
        this->RenderAsTriangles(anariSampler, property, poly, vertices, indexArray, vertexNormals,
          textureCoords, pointValueTextureCoords, pointColors, attributeArrays, cellFlag);

      if (anariSurface != nullptr)
      {
        this->AddSurface(anariSurface, reverse, 3, cellOffset);
      }
    }
  }
}

//----------------------------------------------------------------------------
anari::Surface vtkAnariPolyDataMapperNodeInternals::RenderAsTriangles(anari::Sampler anariSampler,
  vtkProperty* property, vtkPolyData* poly, std::vector<vec3>& vertices,
  std::vector<uint32_t>& indexArray, std::vector<vec3>& normals, std::vector<vec2>& textureCoords,
  std::vector<vec2>& pointValueTextureCoords, std::vector<vec4>& pointColors,
  AttributeArrayCollection& attributeArrays, int cellFlag)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::RenderAsTriangles", vtkAnariProfiling::LIME);
  // Geometries in ANARI are objects that describe the spatial representation of a surface
  anari::Geometry triangleGeometry = nullptr;
  size_t numVertices = vertices.size();
  size_t numTriangles = indexArray.size() / 3;
  int geometryId = 0;

  auto updateResponsibility = this->InheritInterface->GetBaseUpdateResponsibility();

  if (numVertices > 0)
  {
    geometryId = this->TrianglesId++;

    triangleGeometry = this->InheritInterface->InitializeTriangles(poly, property, vertices,
      indexArray, normals, textureCoords, pointValueTextureCoords, pointColors, cellFlag);
    std::string usdTriangleName =
      this->ActorName + this->InheritInterface->GetTrianglesPostfix() + vtk::to_string(geometryId);

    anari::setParameter(this->AnariDevice->GetHandle(), triangleGeometry, "name", ANARI_STRING,
      usdTriangleName.c_str());

    if (updateResponsibility.Positions)
    {
      // Vertices
      auto positionArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC3, numVertices);
      {
        auto positionArrayPtr = anari::map<vec3>(this->AnariDevice->GetHandle(), positionArray);

        for (size_t i = 0; i < numVertices; i++)
        {
          positionArrayPtr[i] = vertices[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), positionArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), triangleGeometry, "vertex.position", positionArray);
    }
  }
  else
  {
    char buffer[50];
    auto result =
      vtk::format_to_n(buffer, 50, "[RenderAsTriangles] numVertices = {:d}", numVertices);
    *result.out = '\0';
    vtkDebugWithObjectMacro(this->Owner, << buffer);
    return nullptr;
  }

  // Optional indices
  if (updateResponsibility.Indices && numTriangles > 0)
  {
    auto indicesArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_UINT32_VEC3, numTriangles);
    {
      auto indicesArrayPtr = anari::map<uvec3>(this->AnariDevice->GetHandle(), indicesArray);

      for (size_t i = 0, j = 0; i < numTriangles; i++, j += 3)
      {
        indicesArrayPtr[i] = uvec3{ indexArray[j], indexArray[j + 1], indexArray[j + 2] };
      }

      anari::unmap(this->AnariDevice->GetHandle(), indicesArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), triangleGeometry, "primitive.index", indicesArray);
  }

  // Vertex normals
  size_t numNormals = normals.size();

  if (updateResponsibility.Normals && numNormals > 0)
  {
    auto normalArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC3, numNormals);
    {
      auto normalArrayPtr = anari::map<vec3>(this->AnariDevice->GetHandle(), normalArray);

      for (size_t i = 0; i < numNormals; i++)
      {
        normalArrayPtr[i] = normals[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), normalArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), triangleGeometry, "vertex.normal", normalArray);
  }

  // Texture Coordinates
  size_t numPointValueTextureCoords = pointValueTextureCoords.size();
  size_t numTextureCoords = textureCoords.size();

  if (updateResponsibility.Texcoords && (numTextureCoords > 0 || numPointValueTextureCoords > 0))
  {
    anari::Array1D tcoordsArray = nullptr;

    if (numPointValueTextureCoords > 0)
    {
      tcoordsArray = anari::newArray1D(
        this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numPointValueTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numPointValueTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = pointValueTextureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }
    else
    {
      tcoordsArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = textureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), triangleGeometry, "vertex.attribute0", tcoordsArray);
  }

  // Per point color
  size_t numPointColors = pointColors.size();

  if (updateResponsibility.Colors && numPointColors > 0)
  {
    if (cellFlag == 0)
    {
      anari::Array1D colorArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC4, numPointColors);
      {
        auto colorArrayPtr = anari::map<vec4>(this->AnariDevice->GetHandle(), colorArray);

        for (size_t i = 0; i < numPointColors; i++)
        {
          colorArrayPtr[i] = pointColors[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), colorArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), triangleGeometry, "vertex.color", colorArray);
    }
    else
    {
      int colorRepeatCount = numTriangles / (numPointColors > 0 ? numPointColors : 1);
      colorRepeatCount = colorRepeatCount <= 0 ? 1 : colorRepeatCount;

      anari::Array1D colorArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC4, numTriangles);
      {
        auto colorArrayPtr = anari::map<vec4>(this->AnariDevice->GetHandle(), colorArray);

        for (size_t i = 0; i < numPointColors; i++)
        {
          for (int j = 0; j < colorRepeatCount; j++)
          {
            size_t idx = (colorRepeatCount * i) + j;

            if (idx < numTriangles)
            {
              colorArrayPtr[idx] = pointColors[i];
            }
          }
        }

        anari::unmap(this->AnariDevice->GetHandle(), colorArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), triangleGeometry, "primitive.color", colorArray);
    }
  }

  // Attributes
  SetAttributeArrays(attributeArrays, triangleGeometry);

  // Set timing data
  SetGeometryTime(triangleGeometry);

  // Link geometry to other anari objects
  anari::commitParameters(this->AnariDevice->GetHandle(), triangleGeometry);
  // Geometries are matched with appearance information through Surfaces.
  // These take a geometry, which defines the spatial representation, and
  // applies either full-object or per-primitive color and material information
  auto anariSurface = anari::newObject<anari::Surface>(this->AnariDevice->GetHandle());
  std::string surfaceName = this->ActorName + "_surface" +
    this->InheritInterface->GetTrianglesPostfix() + vtk::to_string(geometryId);
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSurface, "name", ANARI_STRING, surfaceName.c_str());
  anari::setAndReleaseParameter(
    this->AnariDevice->GetHandle(), anariSurface, "geometry", triangleGeometry);

  anari::Material anariMaterial = nullptr;

  if (((numTextureCoords > 0) || (numPointValueTextureCoords > 0)) && anariSampler != nullptr)
  {
    anariMaterial = this->MakeMaterial(property, nullptr, anariSampler);
  }
  else
  {
    if (anariSampler != nullptr)
    {
      anari::release(this->AnariDevice->GetHandle(), anariSampler);
    }

    const char* colorStr = pointColors.size() > 0 ? "color" : nullptr;
    anariMaterial = this->MakeMaterial(property, nullptr, nullptr, colorStr);
  }

  if (anariMaterial != nullptr)
  {
    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), anariSurface, "material", anariMaterial);
  }

  anari::commitParameters(this->AnariDevice->GetHandle(), anariSurface);
  return anariSurface;
}

//----------------------------------------------------------------------------
anari::Surface vtkAnariPolyDataMapperNodeInternals::RenderAsCylinders(anari::Sampler anariSampler,
  vtkProperty* property, vtkPolyData* poly, std::vector<vec3>& vertices,
  std::vector<uint32_t>& indexArray, double lineWidth, vtkDataArray* scaleArray,
  vtkPiecewiseFunction* scaleFunction, std::vector<vec2>& textureCoords,
  std::vector<vec2>& pointValueTextureCoords, std::vector<vec4>& pointColors,
  AttributeArrayCollection& attributeArrays, int cellFlag)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::RenderAsCylinders", vtkAnariProfiling::LIME);

  // Geometries in ANARI are objects that describe the spatial representation of a surface
  anari::Geometry cylinderGeometry = nullptr;
  size_t numVertices = vertices.size();
  size_t numCylinders = indexArray.size() / 2;

  int geometryId = 0;

  auto updateResponsibility = this->InheritInterface->GetBaseUpdateResponsibility();

  if (numVertices > 0)
  {
    geometryId = this->CylindersId++;

    cylinderGeometry =
      this->InheritInterface->InitializeCylinders(poly, property, vertices, indexArray, lineWidth,
        scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors, cellFlag);
    std::string usdCylinderName =
      this->ActorName + this->InheritInterface->GetCylindersPostfix() + vtk::to_string(geometryId);

    anari::setParameter(this->AnariDevice->GetHandle(), cylinderGeometry, "name", ANARI_STRING,
      usdCylinderName.c_str());

    if (updateResponsibility.Positions)
    {
      // Vertex positions
      auto positionArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC3, numVertices);
      {
        auto positionArrayPtr = anari::map<vec3>(this->AnariDevice->GetHandle(), positionArray);

        for (size_t i = 0; i < numVertices; i++)
        {
          positionArrayPtr[i] = vertices[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), positionArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), cylinderGeometry, "vertex.position", positionArray);
    }
  }
  else
  {
    char buffer[50];
    auto result =
      vtk::format_to_n(buffer, 50, "[RenderAsCylinders] numVertices = {:d}", numVertices);
    *result.out = '\0';
    vtkDebugWithObjectMacro(this->Owner, << buffer);
    return nullptr;
  }

  // Optional indices
  if (updateResponsibility.Indices && numCylinders > 0)
  {
    auto indicesArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_UINT32_VEC2, numCylinders);
    {
      auto indicesArrayPtr = anari::map<uvec2>(this->AnariDevice->GetHandle(), indicesArray);

      for (size_t i = 0, j = 0; i < numCylinders; i++, j += 2)
      {
        indicesArrayPtr[i] = uvec2{ indexArray[j], indexArray[j + 1] };
      }

      anari::unmap(this->AnariDevice->GetHandle(), indicesArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), cylinderGeometry, "primitive.index", indicesArray);
  }

  // Radius
  if (updateResponsibility.Scales)
  {
    if (scaleArray != nullptr) // per cylinder radius
    {
      auto radiusArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32, numCylinders);
      {
        auto radiusArrayPtr = anari::map<float>(this->AnariDevice->GetHandle(), radiusArray);

        for (size_t i = 0; i < numCylinders; i++)
        {
          float avgRadius = (*scaleArray->GetTuple(indexArray[i * 2]) +
                              *scaleArray->GetTuple(indexArray[(i * 2) + 1])) *
            0.5f;
          radiusArrayPtr[i] = MapThroughPWF(avgRadius, scaleFunction);
        }

        anari::unmap(this->AnariDevice->GetHandle(), radiusArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), cylinderGeometry, "primitive.radius", radiusArray);
    }
    else
    {
      anari::setParameter(
        this->AnariDevice->GetHandle(), cylinderGeometry, "radius", static_cast<float>(lineWidth));
    }
  }

  // Texture Coordinates
  size_t numTextureCoords = textureCoords.size();
  size_t numPointValueTextureCoords = pointValueTextureCoords.size();

  if (updateResponsibility.Texcoords && (numTextureCoords > 0 || numPointValueTextureCoords > 0))
  {
    anari::Array1D tcoordsArray = nullptr;

    if (numPointValueTextureCoords > 0)
    {
      tcoordsArray = anari::newArray1D(
        this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numPointValueTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numPointValueTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = pointValueTextureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }
    else
    {
      tcoordsArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = textureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), cylinderGeometry, "vertex.attribute0", tcoordsArray);
  }

  // Per point color
  size_t numPointColors = pointColors.size();

  if (updateResponsibility.Colors && numPointColors > 0)
  {
    anari::Array1D colorArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC4, numPointColors);
    {
      auto colorArrayPtr = anari::map<vec4>(this->AnariDevice->GetHandle(), colorArray);

      for (size_t i = 0; i < numPointColors; i++)
      {
        colorArrayPtr[i] = pointColors[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), colorArray);
    }

    if (cellFlag == 0)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), cylinderGeometry, "vertex.color", colorArray);
    }
    else
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), cylinderGeometry, "primitive.color", colorArray);
    }
  }

  // Attributes
  SetAttributeArrays(attributeArrays, cylinderGeometry);

  // Set timing data
  SetGeometryTime(cylinderGeometry);

  // Link geometry to other anari objects
  anari::commitParameters(this->AnariDevice->GetHandle(), cylinderGeometry);
  // Geometries are matched with appearance information through Surfaces.
  // These take a geometry, which defines the spatial representation, and
  // applies either full-object or per-primitive color and material information
  auto anariSurface = anari::newObject<anari::Surface>(this->AnariDevice->GetHandle());
  std::string surfaceName = this->ActorName + "_surface" +
    this->InheritInterface->GetCylindersPostfix() + vtk::to_string(geometryId);
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSurface, "name", ANARI_STRING, surfaceName.c_str());
  anari::setAndReleaseParameter(
    this->AnariDevice->GetHandle(), anariSurface, "geometry", cylinderGeometry);

  anari::Material anariMaterial = nullptr;

  if (((numTextureCoords > 0) || (numPointValueTextureCoords > 0)) && anariSampler != nullptr)
  {
    anariMaterial = this->MakeMaterial(property, nullptr, anariSampler);
  }
  else
  {
    if (anariSampler != nullptr)
    {
      anari::release(this->AnariDevice->GetHandle(), anariSampler);
    }

    const char* colorStr = pointColors.size() > 0 ? "color" : nullptr;
    anariMaterial = this->MakeMaterial(property, nullptr, nullptr, colorStr);
  }

  if (anariMaterial != nullptr)
  {
    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), anariSurface, "material", anariMaterial);
  }

  anari::commitParameters(this->AnariDevice->GetHandle(), anariSurface);
  return anariSurface;
}

//----------------------------------------------------------------------------
anari::Surface vtkAnariPolyDataMapperNodeInternals::RenderAsCurves(anari::Sampler anariSampler,
  vtkProperty* property, vtkPolyData* poly, std::vector<vec3>& vertices,
  std::vector<uint32_t>& indexArray, double lineWidth, vtkDataArray* scaleArray,
  vtkPiecewiseFunction* scaleFunction, std::vector<vec2>& textureCoords,
  std::vector<vec2>& pointValueTextureCoords, std::vector<vec4>& pointColors,
  AttributeArrayCollection& attributeArrays, int cellFlag)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::RenderAsCurves", vtkAnariProfiling::LIME);
  // Geometries in ANARI are objects that describe the spatial representation of a surface
  anari::Geometry curveGeometry = nullptr;

  size_t numVertices = vertices.size();
  size_t numIndices = indexArray.size();

  int geometryId = 0;

  auto updateResponsibility = this->InheritInterface->GetBaseUpdateResponsibility();

  if (numVertices > 0)
  {
    geometryId = this->CurvesId++;

    curveGeometry =
      this->InheritInterface->InitializeCurves(poly, property, vertices, indexArray, lineWidth,
        scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors, cellFlag);
    std::string usdCurveName =
      this->ActorName + this->InheritInterface->GetCurvesPostfix() + vtk::to_string(geometryId);

    anari::setParameter(
      this->AnariDevice->GetHandle(), curveGeometry, "name", ANARI_STRING, usdCurveName.c_str());

    if (updateResponsibility.Positions)
    {
      // Vertex positions
      auto positionArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC3, numVertices);
      {
        auto positionArrayPtr = anari::map<vec3>(this->AnariDevice->GetHandle(), positionArray);

        for (size_t i = 0; i < numVertices; i++)
        {
          positionArrayPtr[i] = vertices[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), positionArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), curveGeometry, "vertex.position", positionArray);
    }
  }
  else
  {
    char buffer[50];
    auto result = vtk::format_to_n(buffer, 50, "[RenderAsCurves] numVertices = {:d}", numVertices);
    *result.out = '\0';
    vtkDebugWithObjectMacro(this->Owner, << buffer);
    return nullptr;
  }

  // Optional indices
  if (updateResponsibility.Indices && numIndices > 0)
  {
    auto indicesArray = anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_UINT32, numIndices);
    {
      auto indicesArrayPtr = anari::map<uint32_t>(this->AnariDevice->GetHandle(), indicesArray);

      for (size_t i = 0; i < numIndices; i++)
      {
        indicesArrayPtr[i] = indexArray[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), indicesArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), curveGeometry, "primitive.index", indicesArray);
  }

  // Radius
  if (updateResponsibility.Scales)
  {
    if (scaleArray != nullptr)
    {
      size_t numRadius = scaleArray->GetNumberOfTuples();

      auto radiusArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32, numRadius);
      {
        auto radiusArrayPtr = anari::map<float>(this->AnariDevice->GetHandle(), radiusArray);

        for (size_t i = 0; i < numRadius; i++)
        {
          radiusArrayPtr[i] = MapThroughPWF(*scaleArray->GetTuple(i), scaleFunction);
        }

        anari::unmap(this->AnariDevice->GetHandle(), radiusArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), curveGeometry, "vertex.radius", radiusArray);
    }
    else
    {
      anari::setParameter(
        this->AnariDevice->GetHandle(), curveGeometry, "radius", static_cast<float>(lineWidth));
    }
  }

  // Texture Coordinates
  size_t numTextureCoords = textureCoords.size();
  size_t numPointValueTextureCoords = pointValueTextureCoords.size();

  if (updateResponsibility.Texcoords && (numTextureCoords > 0 || numPointValueTextureCoords > 0))
  {
    anari::Array1D tcoordsArray = nullptr;

    if (numPointValueTextureCoords > 0)
    {
      tcoordsArray = anari::newArray1D(
        this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numPointValueTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numPointValueTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = pointValueTextureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }
    else
    {
      tcoordsArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = textureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), curveGeometry, "vertex.attribute0", tcoordsArray);
  }

  // Per point color
  size_t numPointColors = pointColors.size();

  if (updateResponsibility.Colors && numPointColors > 0)
  {
    anari::Array1D colorArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC4, numPointColors);
    {
      auto colorArrayPtr = anari::map<vec4>(this->AnariDevice->GetHandle(), colorArray);

      for (size_t i = 0; i < numPointColors; i++)
      {
        colorArrayPtr[i] = pointColors[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), colorArray);
    }

    if (cellFlag == 0)
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), curveGeometry, "vertex.color", colorArray);
    }
    else
    {
      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), curveGeometry, "primitive.color", colorArray);
    }
  }

  // Attributes
  SetAttributeArrays(attributeArrays, curveGeometry);

  // Set timing data
  SetGeometryTime(curveGeometry);

  // Link geometry to other anari objects
  anari::commitParameters(this->AnariDevice->GetHandle(), curveGeometry);
  // Geometries are matched with appearance information through Surfaces.
  // These take a geometry, which defines the spatial representation, and
  // applies either full-object or per-primitive color and material information
  auto anariSurface = anari::newObject<anari::Surface>(this->AnariDevice->GetHandle());
  std::string surfaceName = this->ActorName + "_surface" +
    this->InheritInterface->GetCurvesPostfix() + vtk::to_string(geometryId);
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSurface, "name", ANARI_STRING, surfaceName.c_str());
  anari::setAndReleaseParameter(
    this->AnariDevice->GetHandle(), anariSurface, "geometry", curveGeometry);

  anari::Material anariMaterial = nullptr;

  if (((numTextureCoords > 0) || (numPointValueTextureCoords > 0)) && anariSampler != nullptr)
  {
    anariMaterial = this->MakeMaterial(property, nullptr, anariSampler);
  }
  else
  {
    if (anariSampler != nullptr)
    {
      anari::release(this->AnariDevice->GetHandle(), anariSampler);
    }

    const char* colorStr = pointColors.size() > 0 ? "color" : nullptr;
    anariMaterial = this->MakeMaterial(property, nullptr, nullptr, colorStr);
  }

  if (anariMaterial != nullptr)
  {
    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), anariSurface, "material", anariMaterial);
  }

  anari::commitParameters(this->AnariDevice->GetHandle(), anariSurface);
  return anariSurface;
}

//----------------------------------------------------------------------------
anari::Surface vtkAnariPolyDataMapperNodeInternals::RenderAsSpheres(anari::Sampler anariSampler,
  vtkProperty* property, vtkPolyData* poly, std::vector<vec3>& vertices,
  std::vector<uint32_t>& indexArray, double pointSize, vtkDataArray* scaleArray,
  vtkPiecewiseFunction* scaleFunction, std::vector<vec2>& textureCoords,
  std::vector<vec2>& pointValueTextureCoords, std::vector<vec4>& pointColors,
  AttributeArrayCollection& attributeArrays, int cellFlag)
{
  vtkAnariProfiling startProfiling("VTKAPDMNInternals::RenderAsSpheres", vtkAnariProfiling::LIME);

  // Ignore cellFlag, as spheres have only one point
  (void)cellFlag;

  // Geometries in ANARI are objects that describe the spatial representation of a surface
  anari::Geometry sphereGeometry = nullptr;
  size_t numIndices = indexArray.size();
  size_t numVertices = vertices.size();

  int geometryId = 0;

  auto updateResponsibility = this->InheritInterface->GetBaseUpdateResponsibility();

  if (numVertices > 0)
  {
    geometryId = this->SpheresId++;

    sphereGeometry =
      this->InheritInterface->InitializeSpheres(poly, property, vertices, indexArray, pointSize,
        scaleArray, scaleFunction, textureCoords, pointValueTextureCoords, pointColors, cellFlag);

    std::string usdSphereName =
      this->ActorName + this->InheritInterface->GetSpheresPostfix() + vtk::to_string(geometryId);

    anari::setParameter(
      this->AnariDevice->GetHandle(), sphereGeometry, "name", ANARI_STRING, usdSphereName.c_str());

    if (updateResponsibility.Positions)
    {
      // Vertex positions
      auto positionArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC3, numVertices);
      {
        auto positionArrayPtr = anari::map<vec3>(this->AnariDevice->GetHandle(), positionArray);

        for (size_t i = 0; i < numVertices; i++)
        {
          positionArrayPtr[i] = vertices[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), positionArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), sphereGeometry, "vertex.position", positionArray);
    }
  }
  else
  {
    char buffer[50];
    auto result = vtk::format_to_n(buffer, 50, "[RenderAsSpheres] numVertices = {:d}", numVertices);
    *result.out = '\0';
    vtkDebugWithObjectMacro(this->Owner, << buffer);
    return nullptr;
  }

  // Optional indices
  if (updateResponsibility.Indices && numIndices > 0)
  {
    auto indicesArray = anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_UINT32, numIndices);
    {
      auto indicesArrayPtr = anari::map<uint32_t>(this->AnariDevice->GetHandle(), indicesArray);

      for (size_t i = 0; i < numIndices; i++)
      {
        indicesArrayPtr[i] = indexArray[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), indicesArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), sphereGeometry, "primitive.index", indicesArray);
  }

  // Radius
  if (updateResponsibility.Scales)
  {
    if (scaleArray != nullptr) // per sphere radius
    {
      size_t numRadius = scaleArray->GetNumberOfTuples();

      auto radiusArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32, numRadius);
      {
        auto radiusArrayPtr = anari::map<float>(this->AnariDevice->GetHandle(), radiusArray);

        for (size_t i = 0; i < numRadius; i++)
        {
          // radiusArrayPtr[i] = MapThroughPWF(*scaleArray->GetTuple(indexArray[i]), scaleFunction);
          radiusArrayPtr[i] = MapThroughPWF(*scaleArray->GetTuple(i), scaleFunction);
        }

        anari::unmap(this->AnariDevice->GetHandle(), radiusArray);
      }

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), sphereGeometry, "vertex.radius", radiusArray);
    }
    else
    {
      anari::setParameter(
        this->AnariDevice->GetHandle(), sphereGeometry, "radius", static_cast<float>(pointSize));
    }
  }

  // Texture Coordinates
  size_t numTextureCoords = textureCoords.size();
  size_t numPointValueTextureCoords = pointValueTextureCoords.size();

  if (updateResponsibility.Texcoords && (numTextureCoords > 0 || numPointValueTextureCoords > 0))
  {
    anari::Array1D tcoordsArray = nullptr;

    if (numPointValueTextureCoords > 0)
    {
      tcoordsArray = anari::newArray1D(
        this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numPointValueTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numPointValueTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = pointValueTextureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }
    else
    {
      tcoordsArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC2, numTextureCoords);
      {
        auto tcoordsArrayPtr = anari::map<vec2>(this->AnariDevice->GetHandle(), tcoordsArray);

        for (size_t i = 0; i < numTextureCoords; i++)
        {
          tcoordsArrayPtr[i] = textureCoords[i];
        }

        anari::unmap(this->AnariDevice->GetHandle(), tcoordsArray);
      }
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), sphereGeometry, "vertex.attribute0", tcoordsArray);
  }

  // Per point color
  size_t numPointColors = pointColors.size();

  if (updateResponsibility.Colors && numPointColors > 0)
  {
    anari::Array1D colorArray =
      anari::newArray1D(this->AnariDevice->GetHandle(), ANARI_FLOAT32_VEC4, numPointColors);
    {
      auto colorArrayPtr = anari::map<vec4>(this->AnariDevice->GetHandle(), colorArray);

      for (size_t i = 0; i < numPointColors; i++)
      {
        colorArrayPtr[i] = pointColors[i];
      }

      anari::unmap(this->AnariDevice->GetHandle(), colorArray);
    }

    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), sphereGeometry, "vertex.color", colorArray);
  }

  // Attributes
  SetAttributeArrays(attributeArrays, sphereGeometry);

  // Set timing data
  SetGeometryTime(sphereGeometry);

  // Link geometry to other anari objects
  anari::commitParameters(this->AnariDevice->GetHandle(), sphereGeometry);
  // Geometries are matched with appearance information through Surfaces.
  // These take a geometry, which defines the spatial representation, and
  // applies either full-object or per-primitive color and material information
  auto anariSurface = anari::newObject<anari::Surface>(this->AnariDevice->GetHandle());
  std::string surfaceName = this->ActorName + "_surface" +
    this->InheritInterface->GetSpheresPostfix() + vtk::to_string(geometryId);
  anari::setParameter(
    this->AnariDevice->GetHandle(), anariSurface, "name", ANARI_STRING, surfaceName.c_str());
  anari::setAndReleaseParameter(
    this->AnariDevice->GetHandle(), anariSurface, "geometry", sphereGeometry);

  // Get the PBR textures in makeMaterial method
  anari::Material anariMaterial = nullptr; // material;

  if (((numTextureCoords > 0) || (numPointValueTextureCoords > 0)) && anariSampler != nullptr)
  {
    anariMaterial = this->MakeMaterial(property, nullptr, anariSampler);
  }
  else
  {
    if (anariSampler != nullptr)
    {
      anari::release(this->AnariDevice->GetHandle(), anariSampler);
    }

    const char* colorStr = pointColors.size() > 0 ? "color" : nullptr;
    anariMaterial = this->MakeMaterial(property, nullptr, nullptr, colorStr);
  }

  if (anariMaterial != nullptr)
  {
    anari::setAndReleaseParameter(
      this->AnariDevice->GetHandle(), anariSurface, "material", anariMaterial);
  }

  anari::commitParameters(this->AnariDevice->GetHandle(), anariSurface);
  return anariSurface;
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::SetAttributeArrays(
  AttributeArrayCollection& attributeArrays, anari::Geometry& anariGeometry,
  const int reservedAttribs)
{
  for (size_t attribArrayIdx = 0; attribArrayIdx < attributeArrays.size(); ++attribArrayIdx)
  {
    AttributeArray attribArray = attributeArrays[attribArrayIdx];
    size_t numAttribValues = attribArray.Array->GetNumberOfTuples();
    size_t numAttribComponents = attribArray.Array->GetNumberOfComponents();

    const int inputDataType = attribArray.Array->GetDataType();
    bool convertDoubleToFloat = inputDataType == VTK_DOUBLE && this->DoubleToFloatEnabled;
    const int outputDataType = convertDoubleToFloat ? VTK_FLOAT : inputDataType;

    ANARIDataType anariType = ToAnariType(attribArray.Array, convertDoubleToFloat);
    size_t destEltSize = anari::sizeOf(anariType);
    size_t srcEltSize = attribArray.Array->GetDataTypeSize() * numAttribComponents;

    if (destEltSize > 0 &&
      srcEltSize == (destEltSize * (convertDoubleToFloat ? 2 : 1))) // Filter out unusable types
    {
      // Write the data (anariTypeSize == GetDataTypeSize * GetNumberOfComponents)
      anari::Array1D anariArray =
        anari::newArray1D(this->AnariDevice->GetHandle(), anariType, numAttribValues);

      void* anariDest = anariMapArray(this->AnariDevice->GetHandle(), anariArray);

      auto destArray = vtk::TakeSmartPointer(vtkDataArray::CreateDataArray(outputDataType));
      destArray->SetNumberOfComponents(numAttribComponents);
      destArray->SetVoidArray(anariDest, attribArray.Array->GetDataSize(), /*save*/ true);
      destArray->DeepCopy(attribArray.Array);

      anariUnmapArray(this->AnariDevice->GetHandle(), anariArray);

      // Set the array and its name
      std::string attributeIdxString = vtk::to_string(reservedAttribs + attribArrayIdx);
      std::string attributePostfixString = std::string(".attribute") + attributeIdxString;
      std::string attribParamName =
        (attribArray.IsCellArray ? std::string("primitive") : std::string("vertex")) +
        attributePostfixString;
      std::string attribTimeVarParamName = std::string("usd::timeVarying") + attributePostfixString;
      std::string attribNameParamName =
        std::string("usd::attribute") + attributeIdxString + std::string(".name");
      std::string newArrayName = std::string("vtk_") + attribArray.Array->GetName();

      anari::setAndReleaseParameter(
        this->AnariDevice->GetHandle(), anariGeometry, attribParamName.c_str(), anariArray);
      anari::setParameter(this->AnariDevice->GetHandle(), anariGeometry,
        attribTimeVarParamName.c_str(), ANARI_BOOL, &attribArray.IsTimeVarying);
      anari::setParameter(this->AnariDevice->GetHandle(), anariGeometry,
        attribNameParamName.c_str(), ANARI_STRING, newArrayName.c_str());
    }
  }
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNodeInternals::SetGeometryTime(anari::Geometry& anariGeometry)
{
  if (!std::isnan(this->DataTimeStep))
  {
    anari::setParameter(this->AnariDevice->GetHandle(), anariGeometry, "usd::time", ANARI_FLOAT64,
      &this->DataTimeStep);
  }
}

//============================================================================
vtkStandardNewMacro(vtkAnariPolyDataMapperNode);

//----------------------------------------------------------------------------
vtkAnariPolyDataMapperNode::vtkAnariPolyDataMapperNode()
{
  this->Internal = new vtkAnariPolyDataMapperNodeInternals(this);
}

//----------------------------------------------------------------------------
vtkAnariPolyDataMapperNode::~vtkAnariPolyDataMapperNode()
{
  delete this->Internal;
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::Invalidate(bool prepass)
{
  if (prepass)
  {
    this->RenderTime = 0;
  }
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::AnariRenderPoly(vtkAnariActorNode* const anariActorNode,
  vtkPolyData* const poly, double* const diffuse, const double opacity,
  const std::string& materialName, unsigned int compositeIndex)
{
  vtkAnariProfiling startProfiling("VTKAPDMN::AnariRenderPoly", vtkAnariProfiling::GREEN);

  vtkActor* actor = vtkActor::SafeDownCast(anariActorNode->GetRenderable());
  vtkProperty* property = actor->GetProperty();

  auto& selectionInfo = this->Internal->DataSelectionInfo;
  selectionInfo = vtkAnariSceneGraph::SelectionInfo();
  selectionInfo.Prop = actor;
  selectionInfo.CompositeIndex = compositeIndex;
  if (auto* polyDataMapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper()))
  {
    vtkCellData* cellData = poly->GetCellData();
    if (const char* name = polyDataMapper->GetCellIdArrayName())
    {
      // Any integral array: the original ids from vtkGeometryFilterDispatcher can be an
      // implicit array or a vtkAOSDataArrayTemplate<vtkIdType>, not only a vtkIdTypeArray.
      vtkDataArray* cellIds = cellData->GetArray(name);
      if (cellIds && cellIds->IsIntegral() && cellIds->GetNumberOfComponents() == 1)
      {
        selectionInfo.CellIds = cellIds;
      }
    }
    const char* name = polyDataMapper->GetCompositeIdArrayName();
    vtkDataArray* compositeIds = name ? cellData->GetArray(name) : nullptr;
    if (compositeIds && compositeIds->GetDataType() == VTK_UNSIGNED_INT)
    {
      selectionInfo.CompositeIds = compositeIds;
    }
  }

  if (diffuse)
  {
    property->SetColor(diffuse[0], diffuse[1], diffuse[2]);
  }
  else
  {
    property->SetColor(1, 1, 1);
  }

  property->SetOpacity(opacity);
  property->SetMaterialName(materialName.c_str());

  // Geometry
  std::vector<double> outTransformedVertices;
  vtkPolyDataMapperNode::TransformPoints(actor, poly, outTransformedVertices);
  size_t numPositions = outTransformedVertices.size() / 3;

  if (numPositions == 0)
  {
    return;
  }

  std::vector<vec3> vertices;

  vertices.reserve(numPositions);
  for (size_t i = 0; i < numPositions; i++)
  {
    vertices.emplace_back(vec3{ static_cast<float>(outTransformedVertices[i * 3]),
      static_cast<float>(outTransformedVertices[(i * 3) + 1]),
      static_cast<float>(outTransformedVertices[(i * 3) + 2]) });
  }
  // vector::clear doesn't guarantee a reallocation, this way
  // we can force a reallocation
  outTransformedVertices.clear();
  std::vector<double>().swap(outTransformedVertices);

  // ANARI Sampler Transform
  mat4 anariSamplerInTransform = { vec4{ 1.0f, 0.0f, 0.0f, 0.0f }, vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
    vec4{ 0.0f, 0.0f, 1.0f, 0.0f }, vec4{ 0.0f, 0.0f, 0.0f, 1.0f } };
  vtkInformation* info = actor->GetPropertyKeys();

  if (info && info->Has(vtkProp::GENERAL_TEXTURE_TRANSFORM()))
  {
    double* transform = info->Get(vtkProp::GENERAL_TEXTURE_TRANSFORM());
    int length = info->Length(vtkProp::GENERAL_TEXTURE_TRANSFORM());

    if (length == 16)
    {
      anariSamplerInTransform[0] =
        vec4{ static_cast<float>(transform[0]), static_cast<float>(transform[1]),
          static_cast<float>(transform[2]), static_cast<float>(transform[3]) };
      anariSamplerInTransform[1] =
        vec4{ static_cast<float>(transform[4]), static_cast<float>(transform[5]),
          static_cast<float>(transform[6]), static_cast<float>(transform[7]) };
      anariSamplerInTransform[2] =
        vec4{ static_cast<float>(transform[8]), static_cast<float>(transform[9]),
          static_cast<float>(transform[10]), static_cast<float>(transform[11]) };
      anariSamplerInTransform[3] =
        vec4{ static_cast<float>(transform[12]), static_cast<float>(transform[13]),
          static_cast<float>(transform[14]), static_cast<float>(transform[15]) };
    }
    else if (length == 9)
    {
      anariSamplerInTransform[0] = vec4{ static_cast<float>(transform[0]),
        static_cast<float>(transform[1]), static_cast<float>(transform[2]), 0.0f };
      anariSamplerInTransform[1] = vec4{ static_cast<float>(transform[3]),
        static_cast<float>(transform[4]), static_cast<float>(transform[5]), 0.0f };
      anariSamplerInTransform[2] = vec4{ static_cast<float>(transform[6]),
        static_cast<float>(transform[7]), static_cast<float>(transform[8]), 0.0f };
      anariSamplerInTransform[3] = vec4{ 0.0f, 0.0f, 0.0f, 1.0f };
    }
    else
    {
      vtkWarningWithObjectMacro(
        actor, "[AnariRenderPoly] Unsupported texture transform length: " << length);
    }
  }

  // cellFlag == 0 => PointData - length must equal the number of points
  // cellFlag == 1 => CellData - length must equal number of cells
  // cellFlag == 2 => FieldData - global properties of the data - no length restrictions

  // Geometry
  int cellFlag = -1;
  vtkUnsignedCharArray* mapperColors = nullptr;  // vColors
  vtkFloatArray* mapperColorCoords = nullptr;    // vColorCoordinates
  vtkImageData* mapperColorTextureMap = nullptr; // pColorTextureMap

  vtkMapper* mapper = actor->GetMapper();
  if (mapper)
  {
    // Geometry
    mapperColors = mapper->MapScalars(poly, 1.0, cellFlag);

    // Material
    mapperColorCoords = mapper->GetColorCoordinates();
    mapperColorTextureMap = mapper->GetColorTextureMap();
  }

  // texture
  std::vector<vec2> pointValueTextureCoords;
  vtkDataArray* da = poly->GetPointData()->GetTCoords();

  vtkDataArray* cellTCoords = poly->GetCellData()->GetTCoords();
  std::vector<vec2> cellValueTextureCoords;

  if (da != nullptr)
  {
    const int numPointValueTextureCoords = da->GetNumberOfTuples();
    for (int i = 0; i < numPointValueTextureCoords; i++)
    {
      pointValueTextureCoords.emplace_back(
        vec2{ static_cast<float>(da->GetTuple(i)[0]), static_cast<float>(da->GetTuple(i)[1]) });
    }
  }

  if (cellTCoords != nullptr)
  {
    const int numCellValueTextureCoords = cellTCoords->GetNumberOfTuples();
    for (int i = 0; i < numCellValueTextureCoords; i++)
    {
      cellValueTextureCoords.emplace_back(vec2{ static_cast<float>(cellTCoords->GetTuple(i)[0]),
        static_cast<float>(cellTCoords->GetTuple(i)[1]) });
    }
  }

  vtkSmartPointer<vtkTexture> tmpAlbedoTex;

  if (property->GetInterpolation() == VTK_PBR)
  {
    tmpAlbedoTex = property->GetTexture("albedoTex");
  }
  else
  {
    tmpAlbedoTex = actor->GetTexture();
  }

  // Setup Material or Colors
  std::vector<vec4> pointColors;

  if (mapperColors)
  {
    if (cellFlag == 2 && mapper->GetFieldDataTupleId() > -1)
    {
      // Color comes from field data entry
      bool useMaterial = false;
      // check if field data content says to use a material lookup
      vtkScalarsToColors* s2c = mapper->GetLookupTable();
      bool tryMats = s2c->GetIndexedLookup() && s2c->GetNumberOfAnnotatedValues();

      if (tryMats)
      {
        int cflag2 = -1;
        vtkAbstractArray* scalars = mapper->GetAbstractScalars(poly, mapper->GetScalarMode(),
          mapper->GetArrayAccessMode(), mapper->GetArrayId(), mapper->GetArrayName(), cflag2);

        if (scalars != nullptr)
        {
          vtkVariant v = scalars->GetVariantValue(mapper->GetFieldDataTupleId());
          vtkIdType idx = s2c->GetAnnotatedValueIndex(v);

          if (idx > -1)
          {
            std::string name(s2c->GetAnnotation(idx));
            property->SetMaterialName(name.c_str());
            useMaterial = true;
          }
        }
      }

      if (!useMaterial)
      {
        // Use the color for the field data value
        int ncomps = mapperColors->GetNumberOfComponents();
        uint8_t* mapperColorsPtr = mapperColors->GetPointer(0);
        mapperColorsPtr = mapperColorsPtr + (mapper->GetFieldDataTupleId() * ncomps);
        double diffuseColor[3] = { mapperColorsPtr[0] * property->GetDiffuse() / 255.0,
          mapperColorsPtr[1] * property->GetDiffuse() / 255.0,
          mapperColorsPtr[2] * property->GetDiffuse() / 255.0 };
        property->SetDiffuseColor(diffuseColor);
      }
    }
    else if (cellFlag == 0 || cellFlag == 1)
    {
      int numPointColors = mapperColors->GetNumberOfTuples();
      pointColors.resize(numPointColors);
      int ncomps = mapperColors->GetNumberOfComponents();

      for (int i = 0; i < numPointColors; i++)
      {
        uint8_t* color = mapperColors->GetPointer(ncomps * i);
        float alpha = ncomps == 3 ? 1.0f : (color[3] / 255.0f);

        pointColors[i] = { color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, alpha };
      }
    }
  }
  else
  {
    if (mapperColorCoords && mapperColorTextureMap)
    {
      // color on point interpolated values (subsequently colormapped via 1D LUT)
      const int numOfTuples = mapperColorCoords->GetNumberOfTuples();
      const int ncomps = mapperColorCoords->GetNumberOfComponents();

      const int numTexCoords = ncomps < 2 ? (numOfTuples / 2) : numOfTuples;
      cellValueTextureCoords.resize(numTexCoords);

      for (int i = 0, j = 0; i < numOfTuples && j < numTexCoords; i++, j++)
      {
        vec2 tcoord;

        if (ncomps >= 2)
        {
          tcoord = vec2{ static_cast<float>(mapperColorCoords->GetTuple(i)[0]),
            static_cast<float>(mapperColorCoords->GetTuple(i)[1]) };
        }
        else if (ncomps == 1)
        {
          tcoord = vec2{ static_cast<float>(mapperColorCoords->GetTuple(i)[0]),
            static_cast<float>(mapperColorCoords->GetTuple(++i)[0]) };
        }
        else
        {
          tcoord = vec2{ static_cast<float>(*mapperColorCoords->GetTuple(i)),
            static_cast<float>(*mapperColorCoords->GetTuple(++i)) };
        }

        cellValueTextureCoords[j] = tcoord;
      }
      // The mesh texture coordinates would otherwise take precedence.
      pointValueTextureCoords.clear();

      tmpAlbedoTex = vtkSmartPointer<vtkTexture>::New();
      tmpAlbedoTex->SetInputData(mapperColorTextureMap);
      tmpAlbedoTex->SetUseSRGBColorSpace(false);
    }
  }

  // Extract auxiliary point and cell attribute arrays
  AttributeArrayCollection attributeArrays;
  if (info && info->Has(vtkAnariActorNode::OUTPUT_POINT_AND_CELL_ARRAYS()))
  {
    auto timeVarFunc = [&info](
                         vtkStdString& arrayName, vtkInformationStringVectorKey* infoVectorKey)
    {
      if (info->Has(infoVectorKey))
      {
        for (int i = 0; i < info->Length(infoVectorKey); ++i)
        {
          const char* constantArrayName = info->Get(infoVectorKey, i);
          if (arrayName == constantArrayName) // If the array is a constant array
            return false;
        }
      }
      return true;
    };

    for (int i = 0; i < poly->GetPointData()->GetNumberOfArrays(); ++i)
    {
      vtkPointData* pointData = poly->GetPointData();
      vtkDataArray* pointArray = pointData->GetArray(i);
      vtkStdString arrayName = pointArray->GetName();

      bool isTimeVarying =
        timeVarFunc(arrayName, vtkAnariActorNode::SCENEGRAPH_TIME_CONSTANT_POINT_ARRAYS());

      if (pointArray != pointData->GetNormals() && pointArray != pointData->GetTCoords())
      {
        attributeArrays.push_back({ pointArray, false, isTimeVarying });
      }
    }
    for (int i = 0; i < poly->GetCellData()->GetNumberOfArrays(); ++i)
    {
      vtkDataArray* cellArray = poly->GetCellData()->GetArray(i);
      vtkStdString arrayName = cellArray->GetName();

      bool isTimeVarying =
        timeVarFunc(arrayName, vtkAnariActorNode::SCENEGRAPH_TIME_CONSTANT_CELL_ARRAYS());

      attributeArrays.push_back({ cellArray, true, isTimeVarying });
    }
  }
  if (info && info->Has(vtkAnariActorNode::OUTPUT_POINT_AND_CELL_ARRAYS_DOUBLE_TO_FLOAT()))
    this->Internal->DoubleToFloatEnabled =
      info->Get(vtkAnariActorNode::OUTPUT_POINT_AND_CELL_ARRAYS_DOUBLE_TO_FLOAT());

  // Set timing data
  this->Internal->DataTimeStep = std::numeric_limits<float>::quiet_NaN();
  if (info && info->Has(vtkDataObject::DATA_TIME_STEP()))
  {
    this->Internal->DataTimeStep = info->Get(vtkDataObject::DATA_TIME_STEP());
  }

  // Scaling
  double length = 1.0;
  if (mapper)
  {
    length = mapper->GetLength();
  }

  int scalingMode = vtkAnariActorNode::GetEnableScaling(actor);
  double pointSize = length / 1000.0 * property->GetPointSize();
  double lineWidth = length / 1000.0 * property->GetLineWidth();

  if (scalingMode == static_cast<int>(vtkAnariActorNode::ScalingMode::ALL_EXACT))
  {
    pointSize = property->GetPointSize();
    lineWidth = property->GetLineWidth();
  }

  // finer control over sphere and cylinders sizes
  vtkDataArray* scaleArray = nullptr;
  vtkPiecewiseFunction* scaleFunction = nullptr;

  if (mapper && (scalingMode > static_cast<int>(vtkAnariActorNode::ScalingMode::ALL_APPROXIMATE)))
  {
    const char* scaleArrayName = vtkAnariActorNode::GetScaleArrayName(actor);
    scaleArray = poly->GetPointData()->GetArray(scaleArrayName);

    if (scalingMode != static_cast<int>(vtkAnariActorNode::ScalingMode::EACH_EXACT))
    {
      scaleFunction = vtkAnariActorNode::GetScaleFunction(actor);
    }
  }

  int connRepresentation = this->Internal->InheritInterface->GetSurfaceRepresentation(property);

  vtkPolyDataMapperNode::vtkPDConnectivity conn;
  vtkPolyDataMapperNode::MakeConnectivity(poly, connRepresentation, conn);
  anari::Extensions anariDeviceExtensions = this->Internal->AnariDevice->GetExtensions();

  if (!conn.vertex_index.empty())
  {
    anari::Surface anariSurface = nullptr;

    if (anariDeviceExtensions.ANARI_KHR_GEOMETRY_SPHERE)
    {
      auto anariSampler = this->Internal->VTKToAnariSampler(
        "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
      anariSurface = this->Internal->RenderAsSpheres(anariSampler, property, poly, vertices,
        conn.vertex_index, pointSize, scaleArray, scaleFunction, cellValueTextureCoords,
        pointValueTextureCoords, pointColors, attributeArrays, cellFlag);
    }

    this->Internal->AddSurface(anariSurface, conn.vertex_reverse, 1, 0);
  }

  const vtkIdType lineOffset = poly->GetNumberOfVerts();
  const vtkIdType polyOffset = lineOffset + poly->GetNumberOfLines();
  const vtkIdType stripOffset = polyOffset + poly->GetNumberOfPolys();

  if (!conn.line_index.empty())
  {
    anari::Surface anariSurface = nullptr;
    size_t stride = 1;

    if (connRepresentation == VTK_POINTS)
    {
      if (anariDeviceExtensions.ANARI_KHR_GEOMETRY_SPHERE)
      {
        auto anariSampler = this->Internal->VTKToAnariSampler(
          "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
        anariSurface = this->Internal->RenderAsSpheres(anariSampler, property, poly, vertices,
          conn.line_index, pointSize, scaleArray, scaleFunction, cellValueTextureCoords,
          pointValueTextureCoords, pointColors, attributeArrays, cellFlag);
      }
    }
    else
    {
      if (anariDeviceExtensions.ANARI_KHR_GEOMETRY_CYLINDER)
      {
        auto anariSampler = this->Internal->VTKToAnariSampler(
          "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
        anariSurface = this->Internal->RenderAsCylinders(anariSampler, property, poly, vertices,
          conn.line_index, lineWidth, scaleArray, scaleFunction, cellValueTextureCoords,
          pointValueTextureCoords, pointColors, attributeArrays, cellFlag);
        stride = 2;
      }
      else if (anariDeviceExtensions.ANARI_KHR_GEOMETRY_CURVE)
      {
        auto anariSampler = this->Internal->VTKToAnariSampler(
          "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
        anariSurface = this->Internal->RenderAsCurves(anariSampler, property, poly, vertices,
          conn.line_index, lineWidth, scaleArray, scaleFunction, cellValueTextureCoords,
          pointValueTextureCoords, pointColors, attributeArrays, cellFlag);
      }
    }

    this->Internal->AddSurface(anariSurface, conn.line_reverse, stride, lineOffset);
  }

  vtkPolyDataMapperNode::vtkPDConnectivity conn2;
  vtkPolyDataMapperNode::MakeConnectivity(poly, VTK_WIREFRAME, conn2);

  if (!conn.triangle_index.empty())
  {
    auto anariSampler = this->Internal->VTKToAnariSampler(
      "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
    this->Internal->RenderSurfaces(anariSampler, actor, poly, vertices, conn.triangle_index, true,
      pointSize, lineWidth, scaleArray, scaleFunction, cellValueTextureCoords,
      pointValueTextureCoords, pointColors, attributeArrays, conn2, cellFlag, conn.triangle_reverse,
      polyOffset);
  }

  if (!conn.strip_index.empty())
  {
    auto anariSampler = this->Internal->VTKToAnariSampler(
      "albedoTex", "attribute0", anariSamplerInTransform, tmpAlbedoTex);
    this->Internal->RenderSurfaces(anariSampler, actor, poly, vertices, conn.strip_index, false,
      pointSize, lineWidth, scaleArray, scaleFunction, cellValueTextureCoords,
      pointValueTextureCoords, pointColors, attributeArrays, conn2, cellFlag, conn.strip_reverse,
      stripOffset);
  }
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::Build(bool prepass)
{
  vtkAnariProfiling startProfiling("VTKAPDMN::Build", vtkAnariProfiling::GREEN);
  if (!prepass)
  {
    return;
  }

  if (!this->RendererNode)
  {
    this->RendererNode =
      static_cast<vtkAnariSceneGraph*>(this->GetFirstAncestorOfType("vtkAnariSceneGraph"));
  }

  if (!this->Internal->AnariDevice)
  {
    this->Internal->SetAnariConfig(this->RendererNode);
  }
  if (!this->InheritInterfaceInitialized())
  {
    this->CreateInheritInterface<vtkAnariPolyDataMapperInheritInterface>();
  }

  auto* actor = GetVtkActor();
  if (this->Internal->ActorObserverTag == 0)
  {
    // Keyed on our own tag: HasObserver() would report anyone's observer.
    vtkNew<PolyDataMapperCallback> cc;
    cc->RendererNode = this->RendererNode;
    this->Internal->ObservedActor = actor;
    this->Internal->ActorObserverTag = actor->AddObserver(vtkCommand::ModifiedEvent, cc);
    cc->Execute(nullptr, vtkCommand::ModifiedEvent, nullptr);
  }
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::Synchronize(bool prepass)
{
  vtkAnariProfiling startProfiling("VTKAPDMN::Synchronize", vtkAnariProfiling::GREEN);

  if (!prepass)
  {
    return;
  }

  if (!this->ActorWasModified())
  {
    return;
  }

  this->ClearSurfaces();

  auto* actor = this->GetVtkActor();
  if (!actor->GetVisibility())
  {
    return;
  }

  this->SetActorNodeName();

  vtkSmartPointer<vtkPolyData> poly;
  vtkPolyDataMapper* polyDataMapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());

  if (polyDataMapper && polyDataMapper->GetNumberOfInputPorts() > 0)
  {
    poly = polyDataMapper->GetInput();
  }
  else
  {
    vtkNew<vtkDataSetSurfaceFilter> geometryExtractor;

    geometryExtractor->SetInputData(actor->GetMapper()->GetInput());
    geometryExtractor->Update();

    poly = geometryExtractor->GetOutput();
  }

  if (!poly)
  {
    return;
  }

  if (!this->ActorWasModified() || !(this->PolyDataMTime < poly->GetMTime()))
  {
    this->RenderTime = this->GetVtkActor()->GetRedrawMTime();
    this->PolyDataMTime = poly->GetMTime();
    return;
  }

  vtkProperty* property = actor->GetProperty();
  std::string materialName = "matte";

  if (property->GetMaterialName() != nullptr)
  {
    materialName = property->GetMaterialName();
  }

  this->AnariRenderPoly(
    this->GetAnariActorNode(), poly, property->GetColor(), property->GetOpacity(), materialName);
  this->MapperMTime = this->GetVtkActor()->GetMapper()->GetMTime();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::Render(bool prepass)
{
  vtkAnariProfiling startProfiling("VTKAPDMN::Render", vtkAnariProfiling::GREEN);

  if (!prepass)
  {
    return;
  }

  this->RenderSurfaceModels();
}

//----------------------------------------------------------------------------
vtkActor* vtkAnariPolyDataMapperNode::GetVtkActor() const
{
  return vtkActor::SafeDownCast(this->GetAnariActorNode()->GetRenderable());
}

//----------------------------------------------------------------------------
vtkAnariActorNode* vtkAnariPolyDataMapperNode::GetAnariActorNode() const
{
  return vtkAnariActorNode::SafeDownCast(this->Parent);
}

//----------------------------------------------------------------------------
bool vtkAnariPolyDataMapperNode::ActorWasModified() const
{
  return this->RenderTime < this->GetVtkActor()->GetRedrawMTime();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::RenderSurfaceModels()
{
  vtkAnariProfiling startProfiling("VTKAPDMN::RenderSurfaceModels", vtkAnariProfiling::GREEN);
  this->Internal->RenderSurfaceModels();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::ClearSurfaces()
{
  vtkAnariProfiling startProfiling("VTKAPDMN::ClearSurfaces", vtkAnariProfiling::GREEN);
  this->Internal->ClearSurfaces();
  this->Internal->ResetIds();
  this->RendererNode->InvalidateSceneStructure();
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::SetActorNodeName()
{
  vtkInformation* info = GetVtkActor()->GetPropertyKeys();
  if (info && info->Has(vtkAnariActorNode::ACTOR_NODE_NAME()))
  {
    this->Internal->ActorName = info->Get(vtkAnariActorNode::ACTOR_NODE_NAME());
  }
  else
  {
    this->Internal->ActorName = "vtk_actor_" + vtk::to_string(this->RendererNode->ReservePropId());
  }
}

//----------------------------------------------------------------------------
bool vtkAnariPolyDataMapperNode::InheritInterfaceInitialized() const
{
  return this->Internal->InheritInterface != nullptr;
}

//----------------------------------------------------------------------------
void vtkAnariPolyDataMapperNode::SetInheritInterface(
  std::shared_ptr<vtkAnariPolyDataMapperInheritInterface> inheritInterface)
{
  inheritInterface->SetDevice(this->Internal->AnariDevice);
  this->Internal->InheritInterface = inheritInterface;
}

VTK_ABI_NAMESPACE_END
