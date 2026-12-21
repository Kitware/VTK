// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "Private/vtkWebGPUVolumeRayCastCoordinatorInternals.h"

#include "Private/vtkWebGPUHelpersPrivate.h"
#include "Private/vtkWebGPUSlangInternals.h"
#include "Private/vtkWebGPUVolumeOpacityExtremes.h"

#include "vtkWebGPUVolumeRayCastMapper.h"

#include "vtkBoundingBox.h"
#include "vtkCamera.h"
#include "vtkContourValues.h"
#include "vtkImageData.h"
#include "vtkLight.h"
#include "vtkLightCollection.h"
#include "vtkMath.h"
#include "vtkMatrix4x4.h"
#include "vtkNew.h"
#include "vtkPlane.h"
#include "vtkPlaneCollection.h"
#include "vtkRenderer.h"
#include "vtkSlangShaderManager.h"
#include "vtkTexture.h"
#include "vtkVolume.h"
#include "vtkVolumeMapper.h"
#include "vtkVolumeProperty.h"
#include "vtkWebGPUConfiguration.h"
#include "vtkWebGPURenderTextureDeviceResource.h"
#include "vtkWebGPURenderWindow.h"
#include "vtkWebGPURenderer.h"
#include "vtkWebGPUShaderProperty.h"
#include "vtkWebGPUTexture.h"
#include "vtkWindow.h"

#include "VolumeCellClassification.h"
#include "VolumeRayCast.h"
#include "vtkVolumeCellClassificationSlang.h"
#include "vtkVolumeRayCastSlang.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <set>
#include <utility>

VTK_ABI_NAMESPACE_BEGIN

namespace
{
// Lengths of the fixed arrays in VolumeRayCast.wgsl, which has to agree with each of them.
constexpr int MaxVolumes = vtkWebGPUVolumeRayCastCoordinator::MaximumNumberOfVolumes;
constexpr int MaxLights = 6;
constexpr int MaxClipPlanes = 6;
constexpr int MaxComponents = 4;
constexpr int MaxIsoValues = 16;
constexpr int Table2DSize = vtkWebGPUVolumeTransferFunction2DSize;
/// A renderer numbers its props from zero without gaps, so the search stops at the first gap; this
/// only bounds it against a renderer that somehow never reports one.
constexpr vtkTypeUInt32 MaxPropsSearched = 65536u;

// Flags shared with VolumeRayCast.wgsl.
enum GlobalFlag : std::uint32_t
{
  FlagJitter = 1u,
  FlagAdaptive = 2u,
  FlagSkipEmpty = 4u,
  FlagFullScreen = 8u,
  FlagHasDepth = 16u,
  FlagDefaultLighting = 32u,
  FlagTwoSidedLighting = 64u,
  FlagPerVolumeBlend = 128u,
  FlagClampDepthToBackface = 256u,
  FlagScattering = 512u,
  FlagScatterAlongRay = 1024u
};

/// The lights a slab of the light volume holds, one to a channel.
constexpr std::uint32_t LightsPerSlab = 4;
/// Texels a side a slab of the light volume has at least, and how many the slabs may have in
/// all: sixty four megabytes of them.
constexpr double LightVolumeSmallest = 16.0;
constexpr double LightVolumeTexels = 8388608.0;
/// How far off its axis a light that is in among the volumes is followed: sixty degrees.
constexpr double LightVolumeWidest = 1.7320508;
/// How many slices of the way to a sample the march follows itself, as NEAR_LIGHT_SLICES has it
/// in VolumeRayCast.wgsl.
constexpr double NearLightSlices = 1.5;
/// Written by the light pass and filtered by the march, which sixteen bit floats allow on every
/// device.
constexpr WGPUTextureFormat LightVolumeFormat = WGPUTextureFormat_RGBA16Float;

/// Single channel float, so the depth comes back as it was written rather than through eight bit
/// colour. The image the mapper hands over is converted to whatever scalar type was asked for.
constexpr WGPUTextureFormat ImageDepthFormat = WGPUTextureFormat_R32Float;

/// Put \a replacement wherever \a marker appears. Every occurrence has to go: the fragment stage
/// leaves by more than one route and each has to write the output, or WGSL quietly zeroes it.
void vtkWebGPUVolumeReplace(
  std::string& source, const std::string& marker, const std::string& replacement)
{
  std::size_t at = source.find(marker);
  if (at == std::string::npos)
  {
    vtkLogF(ERROR, "VolumeRayCast.wgsl no longer carries %s", marker.c_str());
    return;
  }
  while (at != std::string::npos)
  {
    source.replace(at, marker.size(), replacement);
    at = source.find(marker, at + replacement.size());
  }
}

/// The stages that read the fields of a volume's Slang types: the march, and the light pass that
/// asks the same types what casts a shadow.
constexpr WGPUShaderStage SlangHookStages = WGPUShaderStage_Fragment | WGPUShaderStage_Compute;

/// The two volume shaders as vtkWebGPUSlangInternals compiles them.
const vtkWebGPUSlangInternals::Program& SlangCellClassificationSource()
{
  static const vtkWebGPUSlangInternals::Program program{
    reinterpret_cast<const char*>(vtkVolumeCellClassificationSlang), { "classify" }
  };
  return program;
}

const vtkWebGPUSlangInternals::Program& SlangRayCastSource()
{
  static const vtkWebGPUSlangInternals::Program program{
    reinterpret_cast<const char*>(vtkVolumeRayCastSlang), { "vertexMain", "fragmentMain" }
  };
  return program;
}

/// The light pass of the same module. It is compiled apart from the program that draws, since a
/// type may do what only a fragment stage can, such as discard, and still has to draw.
const vtkWebGPUSlangInternals::Program& SlangLightPassSource()
{
  static const vtkWebGPUSlangInternals::Program program{
    reinterpret_cast<const char*>(vtkVolumeRayCastSlang), { "lightMain" }
  };
  return program;
}

/// The module, the types and the search paths that a shader property customizes the Slang ray
/// caster with: empty unless it selects a type for an interface that the ray caster takes.
std::string SlangCustomization(vtkWebGPUShaderProperty* property)
{
  std::string types;
  if (property == nullptr)
  {
    return types;
  }
  for (int i = 0; i < property->GetNumberOfSlangSpecializations(); ++i)
  {
    const char* name = property->GetNthSlangSpecializationInterface(i);
    if (vtkWebGPUSlangInternals::TakesSpecialization(SlangRayCastSource(), name))
    {
      types += std::string("\n") + name + " = " + property->GetNthSlangSpecializationType(i);
    }
  }
  if (types.empty())
  {
    return types;
  }
  const char* module = property->GetSlangModule();
  std::string customization = (module ? module : "") + types;
  for (int i = 0; i < property->GetNumberOfSlangSearchPaths(); ++i)
  {
    customization += std::string("\npath ") + property->GetNthSlangSearchPath(i);
  }
  return customization;
}

/// When a shader property, or what a texture of the fields of its Slang types binds, last
/// changed. The textures are loaded as they are to be bound, which is how one finds that its
/// input or its lookup table has changed, and the resource it binds changes with what it holds.
vtkMTimeType SlangBindingTime(vtkRenderer* renderer, vtkWebGPUShaderProperty* property)
{
  vtkMTimeType time = property->GetMTime();
  for (int i = 0; i < property->GetNumberOfSlangTextures(); ++i)
  {
    vtkTexture* texture = property->GetSlangTexture(property->GetNthSlangTextureName(i));
    if (texture == nullptr)
    {
      continue;
    }
    time = std::max(time, texture->GetMTime());
    if (auto* loaded = vtkWebGPUTexture::SafeDownCast(texture))
    {
      loaded->Render(renderer);
      if (auto resource = loaded->GetDeviceResource())
      {
        time = std::max(time, resource->GetMTime());
      }
    }
  }
  return time;
}

/// The interface of slangkit_volume that the ray caster is written for. Another version differs
/// in what the ray caster uses, and a lower revision of this one has no scatter().
constexpr int SlangVolumeInterfaceVersion = 3;
constexpr int SlangVolumeInterfaceRevision = 1;

/// End the validation error scope that the caller pushed, and return what WebGPU found wrong
/// with what was created inside it: nothing when it took everything. Slang accepts modules whose
/// WGSL, bindings or number of textures WebGPU does not.
std::string PopValidationScope(vtkWebGPURenderWindow* window)
{
  // The configurations share one instance, so another thread that processes its events may be
  // the one that runs the callback. The message is handed over with the flag.
  struct Outcome
  {
    std::atomic<bool> Done{ false };
    std::string Message;
  } outcome;
  WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
  callback.mode = WGPUCallbackMode_AllowProcessEvents;
  callback.userdata1 = &outcome;
  callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message,
                        void* data, void*)
  {
    auto* result = static_cast<Outcome*>(data);
    if (status == WGPUPopErrorScopeStatus_Success && type != WGPUErrorType_NoError)
    {
      result->Message = vtkWebGPUStringViewToStdString(message);
      if (result->Message.empty())
      {
        result->Message = "what the program needs is not valid";
      }
    }
    result->Done.store(true, std::memory_order_release);
  };
  wgpuDevicePopErrorScope(window->GetDevice(), callback);
  auto* configuration = window->GetWGPUConfiguration();
  while (!outcome.Done.load(std::memory_order_acquire))
  {
    configuration->ProcessEvents();
  }
  return outcome.Message;
}

/// Whether SlangKit's volume module has another interface than the ray caster is written for. The
/// ray caster then fails to compile with errors about the names that the module does not have,
/// which do not say why. A module from before the revisions has no kVolumeInterfaceRevision, and
/// the error names it.
bool SlangVolumeModuleDiffers()
{
  const std::string probe = "import slangkit_volume;\n"
                            "[shader(\"fragment\")]\n"
                            "float4 fragmentMain() : SV_Target\n"
                            "{\n"
                            "    static_assert(kVolumeInterfaceVersion == " +
    std::to_string(SlangVolumeInterfaceVersion) +
    " && kVolumeInterfaceRevision >= " + std::to_string(SlangVolumeInterfaceRevision) +
    ", \"slangkit_volume differs\");\n"
    "    return float4(0.f);\n"
    "}\n";
  std::string wgsl;
  std::string error;
  return !vtkWebGPUSlangInternals::CompileSource(
           probe, { "fragmentMain" }, {}, wgsl, error, "VolumeInterfaceVersion") &&
    (error.find("slangkit_volume differs") != std::string::npos ||
      error.find("kVolumeInterfaceRevision") != std::string::npos);
}

/// A pipeline constant, named for the WGSL shaders and by its id for the Slang ones, whose
/// overrides carry the ids rather than the names.
WGPUConstantEntry PipelineConstant(const char* name, int id, bool slang, double value)
{
  static const char* const ids[] = { "0", "1", "2", "3", "4", "5", "6", "7" };
  WGPUConstantEntry entry = WGPU_CONSTANT_ENTRY_INIT;
  entry.key = WGPUStringView{ slang ? ids[id] : name, WGPU_STRLEN };
  entry.value = value;
  return entry;
}

/// The constants of the ray caster, which every pipeline of it is specialized by.
std::array<WGPUConstantEntry, 7> RayCastConstants(bool slang, std::uint32_t volumeCount,
  std::uint32_t blendMode, std::uint32_t passFeatures, std::uint32_t volumeFeatures,
  std::uint32_t componentLimit, std::uint32_t poolKind, bool wholeVolume)
{
  const auto constant = [slang](const char* name, int id, std::uint32_t value)
  { return PipelineConstant(name, id, slang, static_cast<double>(value)); };
  return { constant("VOLUME_COUNT", 0, volumeCount), constant("BLEND_MODE", 1, blendMode),
    constant("PASS_FEATURES", 2, passFeatures), constant("VOLUME_FEATURES", 3, volumeFeatures),
    constant("COMPONENT_LIMIT", 4, componentLimit), constant("POOL_KIND", 5, poolKind),
    constant("WHOLE_VOLUME", 6, wholeVolume ? 1u : 0u) };
}

enum VolumeFlag : std::uint32_t
{
  VolumeFlagShade = 1u,
  VolumeFlagGradientOpacity = 2u,
  VolumeFlagCropping = 4u,
  VolumeFlagNormalFromOpacity = 8u,
  VolumeFlagIndependentComponents = 16u,
  VolumeFlagMasked = 32u,
  VolumeFlagMaskHidesNeighbours = 64u,
  VolumeFlagCellData = 128u,
  VolumeFlagTransfer2D = 256u,
  VolumeFlagTransfer2DYAxisArray = 512u,
  VolumeFlagNearest = 1024u,
  VolumeFlagLabelMap = 2048u,
};

// Must match Light in VolumeRayCast.wgsl.
struct LightData
{
  float AmbientColor[3];
  float ConeAngle;
  float DiffuseColor[3];
  float Exponent;
  float SpecularColor[3];
  std::uint32_t Positional;
  float Direction[3];
  float Padding0;
  float Position[3];
  float Padding1;
  float Attenuation[3];
  float Padding2;
};
static_assert(sizeof(LightData) == 96, "LightData must match the WGSL layout");

// Must match LightVolume in VolumeRayCast.wgsl.
struct LightVolumeData
{
  float WorldToLight[16];
  float LightToWorld[16];
  float Origin[3];
  float Radial;
  float DepthRange[2];
  float SliceLength;
  float Among;
};
static_assert(sizeof(LightVolumeData) == 160, "LightVolumeData must match the WGSL layout");

// Must match GlobalUniforms in VolumeRayCast.wgsl.
struct GlobalUniforms
{
  float ViewProjection[16];
  float InverseViewProjection[16];
  float BoundsMinimum[3];
  float JitterScale;
  float BoundsMaximum[3];
  float EmptyThreshold;
  float CameraPosition[3];
  std::uint32_t NumberOfVolumes;
  float Viewport[4];
  std::uint32_t NumberOfLights;
  std::uint32_t Flags;
  std::uint32_t BlendMode;
  std::uint32_t MaximumSteps;
  float MinimumStepFactor;
  float MaximumStepFactor;
  float AverageRangeMinimum;
  float AverageRangeMaximum;
  float PoolSlotGrid[3];
  float PoolSlotSize;
  std::uint32_t NumberOfIsoValues;
  /// Rows the label map transfer function table has, one per label.
  float LabelRows;
  /// Window and level over the finished colour, as the scale and bias that apply them.
  float FinalColorScale;
  float FinalColorBias;
  /// Iso values of the primary volume, in data units and sorted.
  float IsoValues[MaxIsoValues][4];
  LightData Lights[MaxLights];
  /// The least of the way to a sample that the march follows itself: one sample distance.
  float NearLightLeast;
  /// The furthest any volume of the pass reaches, which is what the light volume holds.
  float ScatteringReach;
  float LightVolumeSlices;
  float LightVolumeStep;
  LightVolumeData LightVolumes[MaxLights];
};
static_assert(sizeof(GlobalUniforms) == 2064, "GlobalUniforms must match the WGSL layout");

// Must match VolumeParams in VolumeRayCast.wgsl.
//
// Anything a volume can have one of per component is a four vector: vtkVolumeProperty carries up
// to four sets of transfer functions and the shader picks between them.
struct VolumeParams
{
  float VolumeMatrix[16];
  float InverseVolumeMatrix[16];
  float Dimensions[3];
  float BaseStep;
  float Spacing[3];
  float BrickSize;
  float PageDimensions[3];
  float CellSize;
  float CellDimensions[3];
  float OpacityUnitDistance;
  float CroppingLower[3];
  float Ambient;
  float CroppingUpper[3];
  float Diffuse;
  /// Turns a raw texel back into a scalar: scalar = texel * ValueScale + ValueBias.
  float ValueScale[4];
  float ValueBias[4];
  /// Range each component's colour and opacity functions were tabulated over.
  float ScalarRangeMinimum[4];
  float ScalarRangeScale[4];
  float GradientOpacityMinimum[4];
  float GradientOpacityScale[4];
  float ComponentWeights[4];
  /// Plane the slice blend mode cuts along, as a normal and an offset in world space.
  float SlicePlane[4];
  std::uint32_t PageOffset;
  std::uint32_t CellOffset;
  std::uint32_t CroppingFlags;
  std::uint32_t Flags;
  std::uint32_t NumberOfClipPlanes;
  std::uint32_t PoolKind;
  std::uint32_t NumberOfComponents;
  float Specular;
  float SpecularPower;
  std::uint32_t PrimaryComponent;
  std::uint32_t BlendMode;
  /// How far a labelled voxel goes from the volume's own transfer functions to its label's.
  float MaskBlendFactor;
  /// The prop this volume belongs to, as hardware selection numbers them.
  std::uint32_t PropId;
  /// Where the extremes of the cells start for the component the intensity modes read.
  std::uint32_t RangeOffset;
  float ScatteringAnisotropy;
  /// Half of the mapper's VolumetricScatteringBlending, and how far back towards a light what
  /// lies in the way still shadows a sample of this volume.
  float ScatteringBlend;
  float ScatteringReach;
  float Padding1[3];
  float ClipPlanes[MaxClipPlanes][4];
};
static_assert(sizeof(VolumeParams) == 528, "VolumeParams must match the WGSL layout");

// Must match Page in VolumeRayCast.wgsl.
struct PageEntry
{
  /// Where the slot is in the pool's grid, ten bits an axis.
  std::uint32_t Slot;
  std::uint32_t Flags;
};
static_assert(sizeof(PageEntry) == 8, "PageEntry must match the WGSL layout");

constexpr std::uint32_t PageResident = 1u;
// The pool a volume's bricks go to, which is chosen by channels rather than components: a second
// transfer function axis array rides in a channel of its own.
vtkWebGPUVolumeBrickPool::Kind PoolKindOf(const vtkWebGPUVolumeRayCastContribution& contribution)
{
  using Kind = vtkWebGPUVolumeBrickPool::Kind;
  if (contribution.PoolChannels > 1)
  {
    return contribution.BytePool ? Kind::ByteRGBA : Kind::FloatRGBA;
  }
  return contribution.BytePool ? Kind::Byte : contribution.ShortPool ? Kind::Short : Kind::Float;
}

// PipelineKey::PoolKind of a pass whose volumes are not all in one pool. Shared with
// VolumeRayCast.wgsl.
constexpr std::uint32_t PoolPerVolume = 4u;
// The brick size of a volume that is kept whole: more voxels than a texture can have a side, so
// that the volume is one brick, and a power of two so that the shader's arithmetic stays exact.
constexpr int WholeBrickSize = 1 << 20;
// How much of a volume kept whole goes to the device in one write.
constexpr std::size_t WholeWriteBytes = std::size_t(64) << 20;
// VolumeParams::RangeOffset of a volume whose cells nothing is known of.
constexpr std::uint32_t NoRanges = 0xffffffffu;

//------------------------------------------------------------------------------
// Must match Volume in VolumeCellClassification.wgsl.
struct ClassificationParams
{
  std::uint32_t CellOffset;
  std::uint32_t CellCount;
  std::uint32_t RangeOffset;
  std::uint32_t TableOffset;
  std::uint32_t FunctionCount;
  std::uint32_t Padding[3];
  float RangeMinimum[4];
  float RangeScale[4];
};
static_assert(
  sizeof(ClassificationParams) == 64, "ClassificationParams must match the WGSL layout");

//------------------------------------------------------------------------------
// How many opacity functions the cells of a volume are held against, or none when the volume
// did not come with what it takes to tell.
int ClassificationFunctions(const vtkWebGPUVolumeRayCastContribution& contribution)
{
  const int* grid = contribution.CellDimensions;
  const std::size_t cells = static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
  const int functions = contribution.IndependentComponents ? contribution.NumberOfComponents : 1;
  if (cells == 0 || contribution.CellMinimum == nullptr || contribution.CellMaximum == nullptr ||
    contribution.OpacityExtremes == nullptr ||
    contribution.OpacityExtremes->size() < functions * vtkWebGPUVolumeOpacityExtremes::Size)
  {
    return 0;
  }
  for (int function = 0; function < functions; ++function)
  {
    const int component =
      contribution.IndependentComponents ? function : contribution.NumberOfComponents - 1;
    if (contribution.CellMinimum[component].size() != cells ||
      contribution.CellMaximum[component].size() != cells)
    {
      return 0;
    }
  }
  return functions;
}

//------------------------------------------------------------------------------
// WGSL reads matrices column by column, VTK stores them row by row.
void CopyMatrix(vtkMatrix4x4* source, float destination[16])
{
  for (int row = 0; row < 4; ++row)
  {
    for (int column = 0; column < 4; ++column)
    {
      destination[column * 4 + row] = static_cast<float>(source->GetElement(row, column));
    }
  }
}

//------------------------------------------------------------------------------
WGPUTextureFormat DepthOnlyFormat(WGPUTextureFormat format)
{
  switch (format)
  {
    case WGPUTextureFormat_Depth24PlusStencil8:
      return WGPUTextureFormat_Depth24Plus;
    case WGPUTextureFormat_Depth32FloatStencil8:
      return WGPUTextureFormat_Depth32Float;
    default:
      return format;
  }
}

//------------------------------------------------------------------------------
bool BoundsIntersect(const double b1[6], const double b2[6])
{
  return !(b1[1] < b2[0] || b1[0] > b2[1] || // X axis
    b1[3] < b2[2] || b1[2] > b2[3] ||        // Y axis
    b1[5] < b2[4] || b1[4] > b2[5]);         // Z axis
}

//------------------------------------------------------------------------------
// Where one input sits in the world and how finely it is cut up. Leaves the transform from the
// texture's unit cube to index space in \a textureToIndex and the one to the world in
// \a volumeMatrix, and returns the length of the shortest edge of a voxel.
double PlaceVolume(const vtkWebGPUVolumeRayCastContribution& contribution,
  vtkMatrix4x4* textureToIndex, vtkMatrix4x4* volumeMatrix, VolumeParams& params)
{
  // Point samples sit on the edges of the volume, so the texture spans centre to centre; cell
  // samples sit half a cell in, so it spans the whole of the grid instead.
  double extent[3];
  for (int i = 0; i < 3; ++i)
  {
    extent[i] = contribution.CellData ? contribution.Dimensions[i]
                                      : std::max(contribution.Dimensions[i] - 1, 1);
  }

  textureToIndex->Identity();
  for (int i = 0; i < 3; ++i)
  {
    textureToIndex->SetElement(i, i, extent[i]);
  }

  vtkNew<vtkMatrix4x4> indexToWorld;
  vtkMatrix4x4::Multiply4x4(contribution.WorldMatrix, contribution.IndexToPhysical, indexToWorld);

  vtkMatrix4x4::Multiply4x4(indexToWorld, textureToIndex, volumeMatrix);
  vtkNew<vtkMatrix4x4> inverseVolumeMatrix;
  vtkMatrix4x4::Invert(volumeMatrix, inverseVolumeMatrix);

  CopyMatrix(volumeMatrix, params.VolumeMatrix);
  CopyMatrix(inverseVolumeMatrix, params.InverseVolumeMatrix);

  // How long one voxel is once the volume is placed in the world.
  double voxel[3];
  for (int axis = 0; axis < 3; ++axis)
  {
    double column[3];
    for (int row = 0; row < 3; ++row)
    {
      column[row] = indexToWorld->GetElement(row, axis);
    }
    voxel[axis] = std::max(vtkMath::Norm(column), 1.0e-9);
    params.Spacing[axis] = static_cast<float>(voxel[axis]);
  }
  for (int i = 0; i < 3; ++i)
  {
    params.Dimensions[i] = static_cast<float>(contribution.Dimensions[i]);
    params.CellDimensions[i] = static_cast<float>(contribution.CellDimensions[i]);
  }
  return std::min({ voxel[0], voxel[1], voxel[2] });
}

//------------------------------------------------------------------------------
// How one input is sampled and shaded: what its property and its mapper say, as opposed to where
// it sits. \a self is who reports what cannot be honoured.
void SetAppearance(const vtkWebGPUVolumeRayCastContribution& contribution, int primaryBlendMode,
  vtkObject* self, VolumeParams& params)
{
  vtkVolumeProperty* property = contribution.Property;
  vtkWebGPUVolumeRayCastMapper* mapper = contribution.Mapper;

  const int components = contribution.NumberOfComponents;
  // Dependent components share the first set of transfer functions, so only that set is
  // consulted for the appearance settings that come in per component.
  const int appearance = contribution.IndependentComponents ? components : 1;
  params.NumberOfComponents = static_cast<std::uint32_t>(components);
  for (int component = 0; component < 4; ++component)
  {
    params.ValueScale[component] = contribution.ValueScale;
    params.ValueBias[component] = contribution.ValueBias;
    params.ScalarRangeMinimum[component] =
      static_cast<float>(contribution.ScalarRange[component][0]);
    params.ScalarRangeScale[component] = static_cast<float>(
      1.0 / (contribution.ScalarRange[component][1] - contribution.ScalarRange[component][0]));

    const double gradientExtent =
      contribution.GradientRange[component][1] - contribution.GradientRange[component][0];
    params.GradientOpacityMinimum[component] =
      static_cast<float>(contribution.GradientRange[component][0]);
    params.GradientOpacityScale[component] =
      static_cast<float>(gradientExtent > 0.0 ? 1.0 / gradientExtent : 1.0);

    params.ComponentWeights[component] =
      component < components ? static_cast<float>(property->GetComponentWeight(component)) : 0.0f;
  }

  // The pool the bricks were uploaded to, which is chosen by channels rather than components:
  // a second transfer function axis array rides in a channel of its own.
  params.PoolKind = static_cast<std::uint32_t>(PoolKindOf(contribution));
  params.CellSize = static_cast<float>(std::max(contribution.CellSize, 1));
  params.OpacityUnitDistance =
    static_cast<float>(std::max(property->GetScalarOpacityUnitDistance(appearance - 1), 1.0e-6));
  params.Ambient = static_cast<float>(property->GetAmbient(appearance - 1));
  params.Diffuse = static_cast<float>(property->GetDiffuse(appearance - 1));
  params.Specular = static_cast<float>(property->GetSpecular(appearance - 1));
  params.SpecularPower = static_cast<float>(property->GetSpecularPower(appearance - 1));
  params.PrimaryComponent = static_cast<std::uint32_t>(contribution.PrimaryComponent);
  params.BlendMode = static_cast<std::uint32_t>(mapper->GetBlendMode());

  params.Flags = 0;
  if (contribution.IndependentComponents)
  {
    params.Flags |= VolumeFlagIndependentComponents;
  }
  if (contribution.CellData)
  {
    params.Flags |= VolumeFlagCellData;
  }
  if (property->GetInterpolationType() == VTK_NEAREST_INTERPOLATION)
  {
    params.Flags |= VolumeFlagNearest;
  }
  params.MaskBlendFactor = std::clamp(contribution.MaskBlendFactor, 0.0f, 1.0f);
  params.PropId = contribution.PropId;
  if (contribution.MaximumLabel > 0)
  {
    params.Flags |= VolumeFlagLabelMap;
  }
  if (contribution.Transfer2D)
  {
    params.Flags |= VolumeFlagTransfer2D;
    if (contribution.Transfer2DHasYAxisArray)
    {
      params.Flags |= VolumeFlagTransfer2DYAxisArray;
    }
  }
  if (contribution.HasMask)
  {
    params.Flags |= VolumeFlagMasked;
    if (contribution.MaskHidesNeighbours)
    {
      params.Flags |= VolumeFlagMaskHidesNeighbours;
    }
  }
  if (property->GetShade(appearance - 1) != 0)
  {
    params.Flags |= VolumeFlagShade;
  }
  // Light thrown only straight on or straight back is thrown nowhere the phase function can say.
  params.ScatteringAnisotropy =
    std::clamp(static_cast<float>(property->GetScatteringAnisotropy()), -0.99f, 0.99f);
  bool anyGradientOpacity = false;
  for (int component = 0; component < appearance; ++component)
  {
    // A property that was never given a gradient opacity function has none to apply, which is
    // how vtkOpenGLGPUVolumeRayCastMapper reads it too. Taking the default one for a function
    // would cost a gradient, six more samples, at every step.
    anyGradientOpacity = anyGradientOpacity ||
      (property->HasGradientOpacity(component) &&
        property->GetDisableGradientOpacity(component) == 0);
  }
  if (anyGradientOpacity)
  {
    params.Flags |= VolumeFlagGradientOpacity;
  }
  if (mapper->GetComputeNormalFromOpacity())
  {
    params.Flags |= VolumeFlagNormalFromOpacity;
  }

  // The slice blend mode cuts along a plane carried by the property, in world space.
  if (primaryBlendMode == vtkVolumeMapper::SLICE_BLEND)
  {
    if (auto* plane = vtkPlane::SafeDownCast(property->GetSliceFunction()))
    {
      double normal[3];
      double origin[3];
      plane->GetNormal(normal);
      plane->GetOrigin(origin);
      if (vtkMath::Normalize(normal) > 0.0)
      {
        for (int i = 0; i < 3; ++i)
        {
          params.SlicePlane[i] = static_cast<float>(normal[i]);
        }
        params.SlicePlane[3] = static_cast<float>(-vtkMath::Dot(normal, origin));
      }
    }
    else if (property->GetSliceFunction() != nullptr)
    {
      vtkWarningWithObjectMacro(self, << "Only vtkPlane is supported as a slice function.");
    }
  }
}

//------------------------------------------------------------------------------
void SetCropping(const vtkWebGPUVolumeRayCastContribution& contribution,
  vtkMatrix4x4* textureToIndex, VolumeParams& params)
{
  vtkWebGPUVolumeRayCastMapper* mapper = contribution.Mapper;

  // Cropping regions are given in the input's own coordinates, so they are brought into the
  // texture coordinates the march works in the same way the OpenGL mapper does.
  if (mapper->GetCropping() != 0)
  {
    params.Flags |= VolumeFlagCropping;
    params.CroppingFlags = static_cast<std::uint32_t>(mapper->GetCroppingRegionFlags());

    double planes[6];
    mapper->GetCroppingRegionPlanes(planes);
    double dataBounds[6];
    contribution.Data->GetBounds(dataBounds);
    for (int axis = 0; axis < 3; ++axis)
    {
      for (int side = 0; side < 2; ++side)
      {
        double& value = planes[2 * axis + side];
        value = std::clamp(value, dataBounds[2 * axis], dataBounds[2 * axis + 1]);
      }
    }

    vtkNew<vtkMatrix4x4> textureToData;
    vtkMatrix4x4::Multiply4x4(contribution.IndexToPhysical, textureToIndex, textureToData);
    vtkNew<vtkMatrix4x4> dataToTexture;
    vtkMatrix4x4::Invert(textureToData, dataToTexture);
    for (int axis = 0; axis < 3; ++axis)
    {
      for (int side = 0; side < 2; ++side)
      {
        double point[4] = { 0.0, 0.0, 0.0, 1.0 };
        point[axis] = planes[2 * axis + side];
        double texture[4];
        dataToTexture->MultiplyPoint(point, texture);
        const float value = static_cast<float>(texture[axis] / texture[3]);
        if (side == 0)
        {
          params.CroppingLower[axis] = value;
        }
        else
        {
          params.CroppingUpper[axis] = value;
        }
      }
    }
  }
}

//------------------------------------------------------------------------------
void SetClipPlanes(
  const vtkWebGPUVolumeRayCastContribution& contribution, vtkObject* self, VolumeParams& params)
{
  // Clipping planes belong to the mapper, so each input is clipped by its own.
  params.NumberOfClipPlanes = 0;
  if (vtkPlaneCollection* planes = contribution.ClippingPlanes)
  {
    vtkCollectionSimpleIterator iterator;
    planes->InitTraversal(iterator);
    while (vtkPlane* plane = planes->GetNextPlane(iterator))
    {
      if (params.NumberOfClipPlanes >= static_cast<std::uint32_t>(MaxClipPlanes))
      {
        vtkWarningWithObjectMacro(
          self, << "Only " << MaxClipPlanes << " clipping planes are supported.");
        break;
      }
      double normal[3];
      double origin[3];
      plane->GetNormal(normal);
      plane->GetOrigin(origin);
      if (vtkMath::Normalize(normal) <= 0.0)
      {
        continue;
      }
      const std::uint32_t slot = params.NumberOfClipPlanes;
      for (int i = 0; i < 3; ++i)
      {
        params.ClipPlanes[slot][i] = static_cast<float>(normal[i]);
      }
      params.ClipPlanes[slot][3] = static_cast<float>(-vtkMath::Dot(normal, origin));
      ++params.NumberOfClipPlanes;
    }
  }
}

//------------------------------------------------------------------------------
// The camera and the viewport of \a renderer. Hands back the inverse of the view projection
// matrix in \a inverseViewProjection.
void SetCamera(vtkRenderer* renderer, vtkMatrix4x4* inverseViewProjection, GlobalUniforms& globals)
{
  vtkCamera* camera = renderer->GetActiveCamera();
  vtkNew<vtkMatrix4x4> view;
  view->DeepCopy(camera->GetModelViewTransformMatrix());
  vtkNew<vtkMatrix4x4> projection;
  projection->DeepCopy(
    camera->GetProjectionTransformMatrix(renderer->GetTiledAspectRatio(), 0.0, 1.0));

  vtkNew<vtkMatrix4x4> viewProjection;
  vtkMatrix4x4::Multiply4x4(projection, view, viewProjection);
  vtkMatrix4x4::Invert(viewProjection, inverseViewProjection);
  CopyMatrix(viewProjection, globals.ViewProjection);
  CopyMatrix(inverseViewProjection, globals.InverseViewProjection);

  double cameraPosition[3];
  camera->GetPosition(cameraPosition);
  for (int i = 0; i < 3; ++i)
  {
    globals.CameraPosition[i] = static_cast<float>(cameraPosition[i]);
  }

  int viewportSize[2];
  int viewportOrigin[2];
  renderer->GetTiledSizeAndOrigin(
    &viewportSize[0], &viewportSize[1], &viewportOrigin[0], &viewportOrigin[1]);
  if (auto* vtkWindow = renderer->GetVTKWindow())
  {
    const int* actual = vtkWindow->GetActualSize();
    viewportOrigin[1] = actual[1] - viewportOrigin[1] - viewportSize[1];
  }
  globals.Viewport[0] = static_cast<float>(viewportOrigin[0]);
  globals.Viewport[1] = static_cast<float>(viewportOrigin[1]);
  globals.Viewport[2] = static_cast<float>(std::max(viewportSize[0], 1));
  globals.Viewport[3] = static_cast<float>(std::max(viewportSize[1], 1));
}

//------------------------------------------------------------------------------
// Whether the near plane can cut into \a box, which is \a diagonal across.
bool NearPlaneReaches(
  vtkMatrix4x4* inverseViewProjection, const vtkBoundingBox& box, double diagonal)
{
  double bounds[6];
  box.GetBounds(bounds);
  vtkBoundingBox nearBox;
  for (int corner = 0; corner < 4; ++corner)
  {
    const double clip[4] = { (corner & 1) != 0 ? 1.0 : -1.0, (corner & 2) != 0 ? 1.0 : -1.0, 0.0,
      1.0 };
    double world[4];
    inverseViewProjection->MultiplyPoint(clip, world);
    nearBox.AddPoint(world[0] / world[3], world[1] / world[3], world[2] / world[3]);
  }
  double nearBounds[6];
  nearBox.GetBounds(nearBounds);
  // Relative to the volume, not to any absolute size: a volume a fraction of a unit across is
  // still a volume, and a fixed margin would swallow it whole.
  const double margin = 1.0e-4 * diagonal;
  for (int i = 0; i < 3; ++i)
  {
    if (nearBounds[2 * i] > bounds[2 * i + 1] + margin ||
      nearBounds[2 * i + 1] < bounds[2 * i] - margin)
    {
      return false;
    }
  }
  return true;
}

//------------------------------------------------------------------------------
void SetIsoValues(
  vtkVolumeProperty* property, int primaryBlendMode, vtkObject* self, GlobalUniforms& globals)
{
  // Iso values belong to the property, and like the blend mode they describe the march rather
  // than one volume, so the primary input settles them.
  globals.NumberOfIsoValues = 0;
  if (primaryBlendMode == vtkVolumeMapper::ISOSURFACE_BLEND)
  {
    vtkContourValues* contours = property->GetIsoSurfaceValues();
    std::vector<float> values;
    for (int i = 0; i < contours->GetNumberOfContours(); ++i)
    {
      if (static_cast<int>(values.size()) >= MaxIsoValues)
      {
        vtkWarningWithObjectMacro(self, << "Only " << MaxIsoValues << " iso values are drawn.");
        break;
      }
      // Kept in data units. Normalizing into the transfer function range would clamp away any
      // value outside it, and with it the ordering the march relies on.
      values.push_back(static_cast<float>(contours->GetValue(i)));
    }
    // The march walks the values in order, so they have to be in order.
    std::sort(values.begin(), values.end());
    for (std::size_t i = 0; i < values.size(); ++i)
    {
      globals.IsoValues[i][0] = values[i];
    }
    globals.NumberOfIsoValues = static_cast<std::uint32_t>(values.size());
  }
}

//------------------------------------------------------------------------------
/// Folds a table into a digest of what the tables hold: FNV-1a over its size and its values.
void Digest(std::uint64_t& digest, const std::vector<std::uint16_t>* table)
{
  const auto fold = [&digest](std::uint64_t value, int bytes)
  {
    for (int byte = 0; byte < bytes; ++byte)
    {
      digest = (digest ^ ((value >> (8 * byte)) & 0xffu)) * 1099511628211ull;
    }
  };
  fold(table != nullptr ? table->size() + 1 : 0, 8);
  if (table != nullptr)
  {
    for (const std::uint16_t value : *table)
    {
      fold(value, 2);
    }
  }
}

//------------------------------------------------------------------------------
void SetLights(vtkRenderer* renderer, vtkObject* self, GlobalUniforms& globals)
{
  vtkCamera* camera = renderer->GetActiveCamera();
  double cameraPosition[3];
  camera->GetPosition(cameraPosition);

  // Lighting follows vtkOpenGLGPUVolumeRayCastMapper: one enabled head light at full intensity is
  // the "default lighting" case most baselines were made with; anything else accumulates ambient,
  // diffuse and specular per light.
  globals.NumberOfLights = 0;
  bool defaultLighting = false;
  if (vtkLightCollection* lightCollection = renderer->GetLights())
  {
    vtkCollectionSimpleIterator iterator;
    lightCollection->InitTraversal(iterator);
    while (vtkLight* light = lightCollection->GetNextLight(iterator))
    {
      if (light->GetSwitch() == 0)
      {
        continue;
      }
      if (globals.NumberOfLights == 0)
      {
        defaultLighting = true;
      }
      if (globals.NumberOfLights >= static_cast<std::uint32_t>(MaxLights))
      {
        vtkWarningWithObjectMacro(
          self, << "Only " << MaxLights << " lights are used to shade a volume.");
        break;
      }
      if (globals.NumberOfLights > 0 || light->GetIntensity() != 1.0 ||
        light->GetLightType() != VTK_LIGHT_TYPE_HEADLIGHT)
      {
        defaultLighting = false;
      }

      LightData& entry = globals.Lights[globals.NumberOfLights];
      const double intensity = light->GetIntensity();
      for (int i = 0; i < 3; ++i)
      {
        entry.AmbientColor[i] = static_cast<float>(light->GetAmbientColor()[i] * intensity);
        entry.DiffuseColor[i] = static_cast<float>(light->GetDiffuseColor()[i] * intensity);
        entry.SpecularColor[i] = static_cast<float>(light->GetSpecularColor()[i] * intensity);
      }

      double position[3];
      double focalPoint[3];
      light->GetTransformedPosition(position);
      light->GetTransformedFocalPoint(focalPoint);
      double direction[3] = { focalPoint[0] - position[0], focalPoint[1] - position[1],
        focalPoint[2] - position[2] };
      if (vtkMath::Normalize(direction) <= 0.0)
      {
        direction[0] = 0.0;
        direction[1] = 0.0;
        direction[2] = -1.0;
      }
      for (int i = 0; i < 3; ++i)
      {
        entry.Direction[i] = static_cast<float>(direction[i]);
        entry.Position[i] = static_cast<float>(position[i]);
      }

      entry.Positional = light->GetPositional() != 0 ? 1u : 0u;
      entry.ConeAngle = static_cast<float>(light->GetConeAngle());
      entry.Exponent = static_cast<float>(light->GetExponent());
      const double* attenuation = light->GetAttenuationValues();
      for (int i = 0; i < 3; ++i)
      {
        entry.Attenuation[i] = static_cast<float>(attenuation[i]);
      }
      ++globals.NumberOfLights;
    }
  }
  if (globals.NumberOfLights == 0)
  {
    // Stand in for the head light the renderer would have created.
    LightData& entry = globals.Lights[0];
    double focalPoint[3];
    camera->GetFocalPoint(focalPoint);
    double direction[3] = { focalPoint[0] - cameraPosition[0], focalPoint[1] - cameraPosition[1],
      focalPoint[2] - cameraPosition[2] };
    vtkMath::Normalize(direction);
    for (int i = 0; i < 3; ++i)
    {
      entry.Direction[i] = static_cast<float>(direction[i]);
      entry.Position[i] = static_cast<float>(cameraPosition[i]);
      entry.DiffuseColor[i] = 1.0f;
      entry.SpecularColor[i] = 1.0f;
    }
    entry.Attenuation[0] = 1.0f;
    entry.ConeAngle = 180.0f;
    globals.NumberOfLights = 1;
    defaultLighting = true;
  }
  if (defaultLighting)
  {
    globals.Flags |= FlagDefaultLighting;
  }
  if (renderer->GetTwoSidedLighting())
  {
    globals.Flags |= FlagTwoSidedLighting;
  }
}
} // anonymous namespace

//------------------------------------------------------------------------------
/// Lay out the light volume: where each light keeps what its rays have gone through on their way
/// across the box of the volumes. A light's rays are the lines along which only the third
/// coordinate of its own space changes, so one column of the texture is one ray. \a voxel is the
/// finest spacing of the volumes. Returns how many texels a side a slab has.
std::uint32_t SetLightVolumes(
  vtkRenderer* renderer, const vtkBoundingBox& box, double voxel, GlobalUniforms& globals)
{
  const double diagonal = std::max(box.GetDiagonalLength(), 1.0e-30);
  const std::uint32_t slabs = (globals.NumberOfLights + LightsPerSlab - 1) / LightsPerSlab;
  // A texel to a voxel along the diagonal, which is as far as any light has to see, as long as
  // the slabs together stay within what the light volume may hold. The size follows the volumes
  // alone, so that turning a light does not make another texture.
  const double wanted = std::ceil(diagonal / std::max(voxel, 1.0e-30));
  const double fits = std::floor(std::cbrt(LightVolumeTexels / std::max(slabs, 1u)));
  const std::uint32_t size =
    static_cast<std::uint32_t>(std::max(std::min(wanted, fits), LightVolumeSmallest));

  double center[3];
  box.GetCenter(center);
  double corners[8][3];
  for (int corner = 0; corner < 8; ++corner)
  {
    box.GetCorner(corner, corners[corner]);
  }

  // The default lighting shades from the camera, as vtkVolumeShaderComposer has it.
  const bool fromCamera = (globals.Flags & FlagDefaultLighting) != 0u &&
    renderer->GetActiveCamera()->GetParallelProjection() == 0;

  for (std::uint32_t index = 0; index < globals.NumberOfLights; ++index)
  {
    const LightData& light = globals.Lights[index];
    LightVolumeData& volume = globals.LightVolumes[index];
    const bool radial = fromCamera || light.Positional != 0u;

    double origin[3] = { 0.0, 0.0, 0.0 };
    double axis[3] = { light.Direction[0], light.Direction[1], light.Direction[2] };
    if (radial)
    {
      double towards[3];
      for (int i = 0; i < 3; ++i)
      {
        origin[i] = fromCamera ? globals.CameraPosition[i] : light.Position[i];
        towards[i] = center[i] - origin[i];
      }
      // Rays that spread out are followed about the one that goes to the middle of the box.
      if (vtkMath::Normalize(towards) > 1.0e-6 * diagonal)
      {
        std::copy_n(towards, 3, axis);
      }
    }
    if (vtkMath::Normalize(axis) <= 0.0)
    {
      axis[0] = 0.0;
      axis[1] = 0.0;
      axis[2] = -1.0;
    }
    double across[2][3];
    vtkMath::Perpendiculars(axis, across[0], across[1], 0.0);

    vtkNew<vtkMatrix4x4> worldToLight;
    worldToLight->Identity();
    const double leastExtent = 1.0e-6 * diagonal;
    double nearest = 1.0;
    double farthest = 1.0;
    double length = 0.0;
    bool among = false;
    if (!radial)
    {
      // A shear: the box between the planes that hold it, across the rays and along them.
      double low[3] = { VTK_DOUBLE_MAX, VTK_DOUBLE_MAX, VTK_DOUBLE_MAX };
      double high[3] = { -VTK_DOUBLE_MAX, -VTK_DOUBLE_MAX, -VTK_DOUBLE_MAX };
      const double* frame[3] = { across[0], across[1], axis };
      for (const auto& corner : corners)
      {
        for (int i = 0; i < 3; ++i)
        {
          const double along = vtkMath::Dot(frame[i], corner);
          low[i] = std::min(low[i], along);
          high[i] = std::max(high[i], along);
        }
      }
      for (int row = 0; row < 3; ++row)
      {
        const double extent = std::max(high[row] - low[row], leastExtent);
        for (int column = 0; column < 3; ++column)
        {
          worldToLight->SetElement(row, column, frame[row][column] / extent);
        }
        worldToLight->SetElement(row, 3, -low[row] / extent);
      }
      length = std::max(high[2] - low[2], leastExtent);
    }
    else
    {
      // A perspective from where the rays start: how far along the axis a point is, and how far
      // off it for every unit along.
      double depths[8];
      double least = VTK_DOUBLE_MAX;
      farthest = leastExtent;
      for (int corner = 0; corner < 8; ++corner)
      {
        double offset[3];
        vtkMath::Subtract(corners[corner], origin, offset);
        depths[corner] = vtkMath::Dot(axis, offset);
        least = std::min(least, depths[corner]);
        farthest = std::max(farthest, depths[corner]);
      }
      // A light in among the volumes has some of them beside it and behind it. It is followed
      // from just in front of it, and no further off its axis than the widest angle.
      nearest = std::max(least, 0.01 * farthest);
      among = least < nearest;
      double low[2] = { -LightVolumeWidest, -LightVolumeWidest };
      double high[2] = { LightVolumeWidest, LightVolumeWidest };
      if (least >= nearest)
      {
        for (int i = 0; i < 2; ++i)
        {
          double lowest = VTK_DOUBLE_MAX;
          double highest = -VTK_DOUBLE_MAX;
          for (int corner = 0; corner < 8; ++corner)
          {
            double offset[3];
            vtkMath::Subtract(corners[corner], origin, offset);
            const double slope = vtkMath::Dot(across[i], offset) / depths[corner];
            lowest = std::min(lowest, slope);
            highest = std::max(highest, slope);
          }
          low[i] = std::max(low[i], lowest);
          high[i] = std::min(high[i], highest);
        }
      }
      for (int row = 0; row < 2; ++row)
      {
        const double extent = std::max(high[row] - low[row], 1.0e-6);
        double direction[3];
        for (int i = 0; i < 3; ++i)
        {
          direction[i] = (across[row][i] - low[row] * axis[i]) / extent;
          worldToLight->SetElement(row, i, direction[i]);
        }
        worldToLight->SetElement(row, 3, -vtkMath::Dot(direction, origin));
      }
      length = std::max(farthest - nearest, leastExtent);
      const double start = vtkMath::Dot(axis, origin);
      for (int i = 0; i < 3; ++i)
      {
        worldToLight->SetElement(2, i, axis[i] / length);
        worldToLight->SetElement(3, i, axis[i]);
      }
      worldToLight->SetElement(2, 3, -(start + nearest) / length);
      worldToLight->SetElement(3, 3, -start);
    }

    vtkNew<vtkMatrix4x4> lightToWorld;
    vtkMatrix4x4::Invert(worldToLight, lightToWorld);
    CopyMatrix(worldToLight, volume.WorldToLight);
    CopyMatrix(lightToWorld, volume.LightToWorld);
    for (int i = 0; i < 3; ++i)
    {
      volume.Origin[i] = static_cast<float>(origin[i]);
    }
    volume.Radial = radial ? 1.0f : 0.0f;
    volume.DepthRange[0] = static_cast<float>(nearest);
    volume.DepthRange[1] = static_cast<float>(farthest);
    volume.SliceLength = static_cast<float>(length / size);
    volume.Among = among ? 1.0f : 0.0f;
  }
  return size;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::BeginFrame()
{
  this->Contributions.clear();
  this->Rendered = false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::Offer(
  const vtkWebGPUVolumeRayCastContribution& contribution)
{
  const bool alreadyHere = std::any_of(this->Contributions.begin(), this->Contributions.end(),
    [&contribution](const vtkWebGPUVolumeRayCastContribution& other)
    { return other.Mapper == contribution.Mapper && other.Port == contribution.Port; });
  if (this->Rendered || alreadyHere)
  {
    this->BeginFrame();
  }

  if (static_cast<int>(this->Contributions.size()) >= MaxVolumes)
  {
    return false;
  }
  this->Contributions.push_back(contribution);
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::Forget(vtkWebGPUVolumeRayCastMapper* mapper)
{
  for (const auto& contribution : this->Contributions)
  {
    if (contribution.Mapper == mapper)
    {
      this->Pool.Forget(contribution.BrickSource);
      this->BrickContent.erase(contribution.BrickSource);
      if (this->WholeOwner == contribution.BrickSource)
      {
        this->ReleaseWholeVolume();
      }
    }
  }
  this->Contributions.erase(std::remove_if(this->Contributions.begin(), this->Contributions.end(),
                              [mapper](const vtkWebGPUVolumeRayCastContribution& contribution)
                              { return contribution.Mapper == mapper; }),
    this->Contributions.end());
  // Whatever was uploaded for that mapper is gone with it.
  this->Layers.clear();
  this->CellLayers.clear();
  this->BindGroup = nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ReleaseGraphicsResources()
{
  this->Contributions.clear();
  this->ReleaseDeviceResources();
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::VolumesCanOverlap() const
{
  for (std::size_t i = 0; i < this->Contributions.size(); ++i)
  {
    double bounds1[6];
    this->Contributions[i].Data->GetBounds(bounds1);

    for (std::size_t j = i + 1; j < this->Contributions.size(); ++j)
    {
      double bounds2[6];
      this->Contributions[j].Data->GetBounds(bounds2);

      if (BoundsIntersect(bounds1, bounds2))
      {
        return true;
      }
    }
  }
  return false;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::AllBlendModesMatch(int& outMode) const
{
  if (this->Contributions.empty())
  {
    return true;
  }

  int firstMode = this->Contributions[0].Mapper->GetBlendMode();
  for (const auto& c : this->Contributions)
  {
    if (c.Mapper->GetBlendMode() != firstMode)
    {
      return false;
    }
  }
  outMode = firstMode;
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ReleaseDeviceResources()
{
  this->Layers.clear();
  this->CellLayers.clear();
  this->Transfer2DLayers.clear();
  this->LabelLayers.clear();
  this->BrickContent.clear();
  this->PageOffsets.clear();
  this->CellOffsets.clear();
  this->CellRangeOffsets.clear();
  this->CellFunctions.clear();
  this->PageDimensions.clear();
  this->VolumeMatrices.clear();
  this->Pool.ReleaseGraphicsResources();
  this->ReleaseWholeVolume();
  this->GlobalUniformBuffer = nullptr;
  this->VolumeParamsBuffer = nullptr;
  this->PageBuffer = nullptr;
  this->PageBufferElements = 0;
  this->PageTable.clear();
  this->CellBuffer = nullptr;
  this->CellBufferElements = 0;
  this->CellRangeBuffer = nullptr;
  this->CellRangeElements = 0;
  this->OpacityExtremesBuffer = nullptr;
  this->OpacityExtremesElements = 0;
  this->ClassificationParamsBuffer = nullptr;
  this->ClassificationParamsElements = 0;
  this->ClassificationPipeline = nullptr;
  this->ClassificationBindGroup = nullptr;
  this->BrickRanges.clear();
  this->BrickOpacity.clear();
  this->ColorTransferFunctions = nullptr;
  this->ColorTransferFunctionsView = nullptr;
  this->OpacityTransferFunctions = nullptr;
  this->OpacityTransferFunctionsView = nullptr;
  this->Transfer2DFunctions = nullptr;
  this->Transfer2DFunctionsView = nullptr;
  this->Transfer2DLayers.clear();
  this->LabelTransferFunctions = nullptr;
  this->LabelTransferFunctionsView = nullptr;
  this->LabelLayers.clear();
  this->LabelRows = 0;
  this->TransferFunctionSampler = nullptr;
  this->OpaqueDepthView = nullptr;
  this->BindGroupLayout = nullptr;
  this->BindGroup = nullptr;
  this->LightTexture = nullptr;
  this->LightView = nullptr;
  this->LightStandIn = nullptr;
  this->LightStandInView = nullptr;
  this->LightBindGroup = nullptr;
  this->LightPipelines.clear();
  this->LightVolumeBuilt.clear();
  this->LightPassRejection.clear();
  this->LightModules.clear();
  this->ShaderModules.clear();
  this->Pipeline = nullptr;
  this->Pipelines.clear();
  this->SlangRejectedPipelines.clear();
  // What a device turned down is tried again on the next one.
  this->SlangBindingRejection.clear();
  this->SlangBindingRejectedProperty = nullptr;
  this->SlangBindingRejectedTime = 0;
  this->ReleaseSlangHooks();
  this->SlangRayCastPrograms.clear();
  this->PipelineColorFormat = WGPUTextureFormat_Undefined;
  this->DeviceIdentity = nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::EnsurePlaceholders(
  vtkWebGPURenderWindow* window)
{
  if (this->TransferFunctionSampler != nullptr)
  {
    return;
  }
  WGPUSamplerDescriptor samplerDescriptor = WGPU_SAMPLER_DESCRIPTOR_INIT;
  samplerDescriptor.label = WGPUStringView{ "TransferFunctionSampler", WGPU_STRLEN };
  samplerDescriptor.addressModeU = WGPUAddressMode_ClampToEdge;
  samplerDescriptor.addressModeV = WGPUAddressMode_ClampToEdge;
  samplerDescriptor.addressModeW = WGPUAddressMode_ClampToEdge;
  samplerDescriptor.magFilter = WGPUFilterMode_Linear;
  samplerDescriptor.minFilter = WGPUFilterMode_Linear;
  this->TransferFunctionSampler =
    vtkWebGPU::Sampler::Acquire(wgpuDeviceCreateSampler(window->GetDevice(), &samplerDescriptor));
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateTransferFunctions(
  vtkWebGPURenderWindow* window)
{
  auto configuration = window->GetWGPUConfiguration();

  if (this->ColorTransferFunctions == nullptr)
  {
    const auto makeArray = [&](const char* label)
    {
      WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
      descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
      descriptor.dimension = WGPUTextureDimension_2D;
      descriptor.size = { TableSize, 1, MaxVolumes * MaxComponents };
      descriptor.format = WGPUTextureFormat_RGBA16Float;
      descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
      descriptor.mipLevelCount = 1;
      descriptor.sampleCount = 1;
      return vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));
    };
    this->ColorTransferFunctions = makeArray("ColorTransferFunctions");
    this->OpacityTransferFunctions = makeArray("OpacityTransferFunctions");

    const auto makeView = [&](vtkWebGPU::Texture& texture, const char* label)
    {
      WGPUTextureViewDescriptor descriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
      descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
      descriptor.format = WGPUTextureFormat_RGBA16Float;
      descriptor.dimension = WGPUTextureViewDimension_2DArray;
      descriptor.baseMipLevel = 0;
      descriptor.mipLevelCount = 1;
      descriptor.baseArrayLayer = 0;
      descriptor.arrayLayerCount = MaxVolumes * MaxComponents;
      return vtkWebGPU::TextureView::Acquire(configuration->CreateView(texture, descriptor));
    };
    this->ColorTransferFunctionsView = makeView(this->ColorTransferFunctions, "ColorTF");
    this->OpacityTransferFunctionsView = makeView(this->OpacityTransferFunctions, "OpacityTF");

    this->Layers.clear();
    this->BindGroup = nullptr;
  }

  // Two dimensional functions are rare enough that the room for them is only taken when a volume
  // of the pass actually asks for one.
  const bool wants2D = std::any_of(this->Contributions.begin(), this->Contributions.end(),
    [](const vtkWebGPUVolumeRayCastContribution& contribution) { return contribution.Transfer2D; });
  if (wants2D && this->Transfer2DFunctions == nullptr)
  {
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "Transfer2DFunctions", WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.size = { Table2DSize, Table2DSize, MaxVolumes * MaxComponents };
    descriptor.format = WGPUTextureFormat_RGBA16Float;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    this->Transfer2DFunctions =
      vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2DArray;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = MaxVolumes * MaxComponents;
    this->Transfer2DFunctionsView = vtkWebGPU::TextureView::Acquire(
      configuration->CreateView(this->Transfer2DFunctions, viewDescriptor));
    this->Transfer2DLayers.clear();
    this->BindGroup = nullptr;
  }
  this->Transfer2DLayers.resize(MaxVolumes);

  // The same for label maps, whose table is as tall as the largest label anyone asks about.
  int wantedRows = 0;
  for (const auto& contribution : this->Contributions)
  {
    wantedRows = std::max(wantedRows, contribution.MaximumLabel + 1);
  }
  if (wantedRows > this->LabelRows)
  {
    this->LabelRows = wantedRows;
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "LabelTransferFunctions", WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.size = { TableSize, static_cast<std::uint32_t>(this->LabelRows), MaxVolumes };
    descriptor.format = WGPUTextureFormat_RGBA16Float;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    this->LabelTransferFunctions =
      vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2DArray;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = MaxVolumes;
    this->LabelTransferFunctionsView = vtkWebGPU::TextureView::Acquire(
      configuration->CreateView(this->LabelTransferFunctions, viewDescriptor));
    this->LabelLayers.clear();
    this->BindGroup = nullptr;
  }
  this->LabelLayers.resize(MaxVolumes);

  this->Layers.resize(MaxVolumes);

  const std::uint32_t bytesPerRow = TableSize * 4 * sizeof(std::uint16_t);
  std::vector<std::uint16_t> opacities;
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    LayerState& layer = this->Layers[index];
    if (layer.Mapper == contribution.Mapper && layer.Port == contribution.Port &&
      layer.ContentTime == contribution.ContentTime)
    {
      continue;
    }

    // One layer per component of this volume, laid out so that the shader can find component c
    // of volume i at layer i * MaxComponents + c.
    const std::size_t stride = static_cast<std::size_t>(TableSize) * 4;
    for (int component = 0; component < contribution.NumberOfComponents; ++component)
    {
      const WGPUOrigin3D destination = { 0, 0,
        static_cast<std::uint32_t>(index * MaxComponents + component) };
      const std::size_t offset = static_cast<std::size_t>(component) * stride;
      configuration->WriteTexture(this->ColorTransferFunctions, bytesPerRow, bytesPerRow,
        contribution.ColorTable->data() + offset, 0, destination, 0, "Color transfer function");
      // Each opacity is in the first channel of its table. The two share a texture, the scalar
      // opacity in its red channel and the gradient opacity in its green one, which leaves a
      // texture binding of the fragment stage to the types of a shader property.
      opacities.assign(contribution.OpacityTable->begin() + static_cast<std::ptrdiff_t>(offset),
        contribution.OpacityTable->begin() + static_cast<std::ptrdiff_t>(offset + stride));
      for (std::size_t texel = 0; texel < static_cast<std::size_t>(TableSize); ++texel)
      {
        opacities[4 * texel + 1] = (*contribution.GradientTable)[offset + 4 * texel];
      }
      configuration->WriteTexture(this->OpacityTransferFunctions, bytesPerRow, bytesPerRow,
        opacities.data(), 0, destination, 0, "Opacity transfer functions");
    }

    layer.Mapper = contribution.Mapper;
    layer.Port = contribution.Port;
    layer.ContentTime = contribution.ContentTime;
  }

  if (this->Transfer2DFunctions != nullptr)
  {
    const std::uint32_t rowBytes2D = Table2DSize * 4 * sizeof(std::uint16_t);
    const std::size_t layerTexels = static_cast<std::size_t>(Table2DSize) * Table2DSize * 4;
    for (std::size_t index = 0; index < this->Contributions.size(); ++index)
    {
      const auto& contribution = this->Contributions[index];
      LayerState& layer = this->Transfer2DLayers[index];
      if (!contribution.Transfer2D || contribution.Transfer2DTable == nullptr ||
        (layer.Mapper == contribution.Mapper && layer.Port == contribution.Port &&
          layer.ContentTime == contribution.ContentTime))
      {
        continue;
      }
      for (int component = 0; component < contribution.NumberOfComponents; ++component)
      {
        const WGPUOrigin3D destination = { 0, 0,
          static_cast<std::uint32_t>(index * MaxComponents + component) };
        configuration->WriteTexture(this->Transfer2DFunctions, rowBytes2D,
          static_cast<std::uint32_t>(layerTexels * sizeof(std::uint16_t)),
          contribution.Transfer2DTable->data() + component * layerTexels, 0, destination, 0,
          "Two dimensional transfer function");
      }
      layer.Mapper = contribution.Mapper;
      layer.Port = contribution.Port;
      layer.ContentTime = contribution.ContentTime;
    }
  }

  if (this->LabelTransferFunctions == nullptr)
  {
    return;
  }
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    LayerState& layer = this->LabelLayers[index];
    if (contribution.MaximumLabel <= 0 || contribution.LabelTable == nullptr ||
      (layer.Mapper == contribution.Mapper && layer.Port == contribution.Port &&
        layer.ContentTime == contribution.ContentTime))
    {
      continue;
    }
    // A layer is written whole, and this volume's table only has the rows its own labels asked
    // for, so it is padded out to the height the tallest of them settled on.
    const std::size_t rowTexels = static_cast<std::size_t>(TableSize) * 4;
    std::vector<std::uint16_t> layerData(rowTexels * this->LabelRows, 0);
    std::copy(contribution.LabelTable->begin(), contribution.LabelTable->end(), layerData.begin());
    const WGPUOrigin3D destination = { 0, 0, static_cast<std::uint32_t>(index) };
    configuration->WriteTexture(this->LabelTransferFunctions, bytesPerRow,
      static_cast<std::uint32_t>(layerData.size() * sizeof(std::uint16_t)), layerData.data(), 0,
      destination, 0, "Label transfer function");
    layer.Mapper = contribution.Mapper;
    layer.Port = contribution.Port;
    layer.ContentTime = contribution.ContentTime;
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateCells(vtkWebGPURenderWindow* window)
{
  // The offsets were settled with the rest of the per volume parameters.
  std::size_t total = 0;
  for (const auto& contribution : this->Contributions)
  {
    const int* grid = contribution.CellDimensions;
    total += static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
  }
  total = std::max<std::size_t>(total, 1);

  // The scalars give the cells their ranges and the transfer functions say what those map to.
  // Only the first is a pass over the cells here, so the two are told apart.
  bool rangesChanged = this->CellBuffer == nullptr || this->CellBufferElements != total ||
    this->CellLayers.size() != this->Contributions.size();
  bool functionsChanged = rangesChanged;
  for (std::size_t index = 0; !rangesChanged && index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    const CellLayerState& layer = this->CellLayers[index];
    rangesChanged = layer.Mapper != contribution.Mapper || layer.Port != contribution.Port ||
      layer.RangesTime != std::max(contribution.BrickTime, contribution.CellsTime);
    functionsChanged = functionsChanged || layer.ContentTime != contribution.ContentTime;
  }
  functionsChanged = functionsChanged || rangesChanged;

  this->BrickRanges.resize(this->Contributions.size());
  this->BrickOpacity.resize(this->Contributions.size());
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const std::array<int, 3>& grid = this->PageDimensions[index];
    const std::size_t pages = static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
    // The pool may have been told to cut its bricks differently since, which need not change how
    // many of them there are.
    const bool recut = this->BrickOpacity[index].size() != pages ||
      this->BrickOpacitySize != this->LayoutBrickSize();
    if (functionsChanged || recut)
    {
      this->UpdateBrickOpacity(index, rangesChanged || recut);
    }
  }
  this->BrickOpacitySize = this->LayoutBrickSize();
  if (!functionsChanged)
  {
    // Nothing changed hands and nothing was edited, so the buffer still holds what it should.
    return;
  }

  this->ClassifyCells(window, rangesChanged);

  this->CellLayers.resize(this->Contributions.size());
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    this->CellLayers[index] = { contribution.Mapper, contribution.Port, contribution.ContentTime,
      std::max(contribution.BrickTime, contribution.CellsTime) };
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateBrickOpacity(
  std::size_t index, bool rangesChanged)
{
  const auto& contribution = this->Contributions[index];
  const std::array<int, 3>& grid = this->PageDimensions[index];
  const std::size_t pages = static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
  std::vector<float>& ranges = this->BrickRanges[index];
  std::vector<float>& opacity = this->BrickOpacity[index];

  const int functions = this->CellFunctions[index];
  if (functions == 0)
  {
    // Nothing is known of the volume, so none of it can be left out.
    ranges.clear();
    opacity.assign(pages, 1.0f);
    return;
  }

  const int* cellGrid = contribution.CellDimensions;
  const int cellSize = contribution.CellSize;
  const int brickSize = this->LayoutBrickSize();
  if (rangesChanged || ranges.size() != pages * functions * 2)
  {
    // A brick holds whatever its cells do, including those its apron reaches into.
    ranges.resize(pages * functions * 2);
    for (int function = 0; function < functions; ++function)
    {
      const int component =
        contribution.IndependentComponents ? function : contribution.NumberOfComponents - 1;
      const float* minimum = contribution.CellMinimum[component].data();
      const float* maximum = contribution.CellMaximum[component].data();
      float* out = ranges.data() + static_cast<std::size_t>(function) * pages * 2;
      for (int bz = 0; bz < grid[2]; ++bz)
      {
        const int z0 = std::clamp(bz * brickSize / cellSize, 0, cellGrid[2] - 1);
        const int z1 = std::clamp((bz + 1) * brickSize / cellSize, z0, cellGrid[2] - 1);
        for (int by = 0; by < grid[1]; ++by)
        {
          const int y0 = std::clamp(by * brickSize / cellSize, 0, cellGrid[1] - 1);
          const int y1 = std::clamp((by + 1) * brickSize / cellSize, y0, cellGrid[1] - 1);
          for (int bx = 0; bx < grid[0]; ++bx)
          {
            const int x0 = std::clamp(bx * brickSize / cellSize, 0, cellGrid[0] - 1);
            const int x1 = std::clamp((bx + 1) * brickSize / cellSize, x0, cellGrid[0] - 1);
            float low = std::numeric_limits<float>::max();
            float high = std::numeric_limits<float>::lowest();
            bool unread = false;
            for (int z = z0; z <= z1; ++z)
            {
              for (int y = y0; y <= y1; ++y)
              {
                const std::size_t row =
                  (static_cast<std::size_t>(z) * cellGrid[1] + y) * cellGrid[0];
                for (int x = x0; x <= x1; ++x)
                {
                  unread = unread || minimum[row + x] > maximum[row + x];
                  low = std::min(low, minimum[row + x]);
                  high = std::max(high, maximum[row + x]);
                }
              }
            }
            // One unread cell could hold anything, and so then could the brick.
            *out++ = unread ? std::numeric_limits<float>::max() : low;
            *out++ = unread ? std::numeric_limits<float>::lowest() : high;
          }
        }
      }
    }
  }

  opacity.assign(pages, 0.0f);
  for (int function = 0; function < functions; ++function)
  {
    const float* extremes = contribution.OpacityExtremes->data() +
      static_cast<std::size_t>(function) * vtkWebGPUVolumeOpacityExtremes::Size;
    // The range the function was tabulated over, which is that of the component it belongs to.
    const int component =
      contribution.IndependentComponents ? function : contribution.NumberOfComponents - 1;
    const double origin = contribution.ScalarRange[component][0];
    const double scale = 1.0 / (contribution.ScalarRange[component][1] - origin);
    const float* range = ranges.data() + static_cast<std::size_t>(function) * pages * 2;
    for (std::size_t page = 0; page < pages; ++page)
    {
      if (range[2 * page] > range[2 * page + 1])
      {
        opacity[page] = 1.0f;
        continue;
      }
      // The entries the device filters a sample from, as VolumeCellClassification.wgsl finds
      // them: the texels of the function sit half an entry in from where its range starts.
      const double first =
        std::max(std::clamp((range[2 * page] - origin) * scale, 0.0, 1.0) * TableSize - 0.5, 0.0);
      const double last = std::max(
        std::clamp((range[2 * page + 1] - origin) * scale, 0.0, 1.0) * TableSize - 0.5, 0.0);
      float low = 0.0f;
      float high = 0.0f;
      vtkWebGPUVolumeOpacityExtremes::Query(extremes, static_cast<int>(std::floor(first)),
        static_cast<int>(std::ceil(last)), low, high);
      opacity[page] = std::max(opacity[page], high);
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ClassifyCells(
  vtkWebGPURenderWindow* window, bool rangesChanged)
{
  auto configuration = window->GetWGPUConfiguration();
  auto device = window->GetDevice();
  bool rebind = this->ClassificationBindGroup == nullptr;

  // One entry per volume saying where its cells, their ranges and its functions are.
  std::vector<ClassificationParams> parameters(
    std::max<std::size_t>(this->Contributions.size(), 1));
  std::size_t total = 0;
  std::size_t rangeCount = 0;
  std::size_t tableCount = 0;
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    const int* grid = contribution.CellDimensions;
    const std::size_t cells = static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
    total += cells;
    const int functions = this->CellFunctions[index];
    ClassificationParams& params = parameters[index];
    params = {};
    if (functions == 0)
    {
      // Left owning no cell, so that its cells read as holding everything.
      continue;
    }
    params.CellOffset = this->CellOffsets[index];
    params.CellCount = static_cast<std::uint32_t>(cells);
    params.RangeOffset = this->CellRangeOffsets[index];
    params.TableOffset = static_cast<std::uint32_t>(tableCount);
    params.FunctionCount = static_cast<std::uint32_t>(functions);
    for (int function = 0; function < functions; ++function)
    {
      const int component =
        contribution.IndependentComponents ? function : contribution.NumberOfComponents - 1;
      const double* range = contribution.ScalarRange[component];
      params.RangeMinimum[function] = static_cast<float>(range[0]);
      params.RangeScale[function] = static_cast<float>(1.0 / (range[1] - range[0]));
    }
    rangeCount += cells * functions;
    tableCount += vtkWebGPUVolumeOpacityExtremes::Size / 2 * functions;
  }
  total = std::max<std::size_t>(total, 1);
  // A binding cannot be left empty.
  rangeCount = std::max<std::size_t>(rangeCount, 1);
  tableCount = std::max<std::size_t>(tableCount, 1);

  if (this->CellBuffer == nullptr || this->CellBufferElements != total)
  {
    this->CellBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(
      total * 2 * sizeof(float), WGPUBufferUsage_Storage, false, "VolumeCells"));
    this->CellBufferElements = total;
    this->BindGroup = nullptr;
    rebind = true;
  }

  if (this->CellRangeBuffer == nullptr || this->CellRangeElements != rangeCount)
  {
    this->CellRangeBuffer =
      vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(rangeCount * 2 * sizeof(float),
        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, false, "VolumeCellRanges"));
    this->CellRangeElements = rangeCount;
    this->BindGroup = nullptr;
    rangesChanged = true;
    rebind = true;
  }
  if (rangesChanged)
  {
    // Unread unless a volume says otherwise.
    std::vector<float> ranges(rangeCount * 2);
    for (std::size_t i = 0; i < rangeCount; ++i)
    {
      ranges[2 * i] = std::numeric_limits<float>::max();
      ranges[2 * i + 1] = std::numeric_limits<float>::lowest();
    }
    for (std::size_t index = 0; index < this->Contributions.size(); ++index)
    {
      const auto& contribution = this->Contributions[index];
      const ClassificationParams& params = parameters[index];
      for (std::uint32_t function = 0; function < params.FunctionCount; ++function)
      {
        const int component = contribution.IndependentComponents
          ? static_cast<int>(function)
          : contribution.NumberOfComponents - 1;
        const float* minimum = contribution.CellMinimum[component].data();
        const float* maximum = contribution.CellMaximum[component].data();
        float* out = ranges.data() +
          2 * (params.RangeOffset + static_cast<std::size_t>(function) * params.CellCount);
        for (std::uint32_t cell = 0; cell < params.CellCount; ++cell)
        {
          out[2 * cell] = minimum[cell];
          out[2 * cell + 1] = maximum[cell];
        }
      }
    }
    configuration->WriteBuffer(
      this->CellRangeBuffer, 0, ranges.data(), ranges.size() * sizeof(float), "VolumeCellRanges");
  }

  if (this->OpacityExtremesBuffer == nullptr || this->OpacityExtremesElements != tableCount)
  {
    this->OpacityExtremesBuffer =
      vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(tableCount * 2 * sizeof(float),
        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, false, "VolumeOpacityExtremes"));
    this->OpacityExtremesElements = tableCount;
    rebind = true;
  }
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const ClassificationParams& params = parameters[index];
    if (params.FunctionCount > 0)
    {
      configuration->WriteBuffer(this->OpacityExtremesBuffer,
        static_cast<std::uint64_t>(params.TableOffset) * 2 * sizeof(float),
        this->Contributions[index].OpacityExtremes->data(),
        params.FunctionCount * vtkWebGPUVolumeOpacityExtremes::Size * sizeof(float),
        "VolumeOpacityExtremes");
    }
  }

  if (this->ClassificationParamsBuffer == nullptr ||
    this->ClassificationParamsElements != parameters.size())
  {
    this->ClassificationParamsBuffer = vtkWebGPU::Buffer::Acquire(
      configuration->CreateBuffer(parameters.size() * sizeof(ClassificationParams),
        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, false, "VolumeCellClassification"));
    this->ClassificationParamsElements = parameters.size();
    rebind = true;
  }
  configuration->WriteBuffer(this->ClassificationParamsBuffer, 0, parameters.data(),
    parameters.size() * sizeof(ClassificationParams), "VolumeCellClassification");

  const bool useSlang = this->UsesSlang();
  if (this->ClassificationPipeline == nullptr || this->ClassificationSlang != useSlang)
  {
    std::string source = reinterpret_cast<const char*>(VolumeCellClassification);
    bool slangSource = false;
    if (useSlang)
    {
      // Null when the compile fails, which this reports once.
      if (const char* compiled =
            vtkWebGPUSlangInternals::GetPassSource(this->Self, SlangCellClassificationSource(), {},
              nullptr, true, this->SlangError, "VolumeCellClassification"))
      {
        source = compiled;
        slangSource = true;
      }
    }
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = vtkWebGPUMakeStringView(source);
    WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    moduleDescriptor.label = WGPUStringView{ "VolumeCellClassification", WGPU_STRLEN };
    moduleDescriptor.nextInChain = &wgsl.chain;
    auto shaderModule =
      vtkWebGPU::ShaderModule::Acquire(wgpuDeviceCreateShaderModule(device, &moduleDescriptor));

    const WGPUConstantEntry constants[2] = { PipelineConstant("TABLE_SIZE", 0, slangSource,
                                               vtkWebGPUVolumeOpacityExtremes::TableSize),
      PipelineConstant("TABLE_LEVELS", 1, slangSource, vtkWebGPUVolumeOpacityExtremes::Levels) };

    // The layout is the shader's own: nothing else binds these buffers this way.
    WGPUComputePipelineDescriptor descriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeCellClassification", WGPU_STRLEN };
    descriptor.compute.module = shaderModule;
    descriptor.compute.entryPoint = WGPUStringView{ "classify", WGPU_STRLEN };
    descriptor.compute.constantCount = 2;
    descriptor.compute.constants = constants;
    this->ClassificationPipeline =
      vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(device, &descriptor));
    this->ClassificationSlang = useSlang;
    rebind = true;
  }

  if (rebind)
  {
    WGPUBindGroupEntry entries[4] = { WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT,
      WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT };
    entries[0].binding = 0;
    entries[0].buffer = this->ClassificationParamsBuffer;
    entries[0].size = this->ClassificationParamsElements * sizeof(ClassificationParams);
    entries[1].binding = 1;
    entries[1].buffer = this->CellRangeBuffer;
    entries[1].size = this->CellRangeElements * 2 * sizeof(float);
    entries[2].binding = 2;
    entries[2].buffer = this->OpacityExtremesBuffer;
    entries[2].size = this->OpacityExtremesElements * 2 * sizeof(float);
    entries[3].binding = 3;
    entries[3].buffer = this->CellBuffer;
    entries[3].size = this->CellBufferElements * 2 * sizeof(float);

    auto layout = vtkWebGPU::BindGroupLayout::Acquire(
      wgpuComputePipelineGetBindGroupLayout(this->ClassificationPipeline, 0));
    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeCellClassification", WGPU_STRLEN };
    descriptor.layout = layout;
    descriptor.entryCount = 4;
    descriptor.entries = entries;
    this->ClassificationBindGroup =
      vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(device, &descriptor));
  }

  // Sixty four cells to a group and, once a row of groups is full, as many rows as it takes.
  constexpr std::uint32_t groupSize = 64;
  constexpr std::uint32_t rowGroups = 65536 / groupSize;
  const std::uint32_t groups = static_cast<std::uint32_t>((total + groupSize - 1) / groupSize);

  // Recorded with the frame, ahead of the pass that reads the cells, so that the frame is still
  // handed to the device as one piece.
  WGPUCommandEncoder encoder = window->GetCommandEncoder();
  if (encoder == nullptr)
  {
    vtkLogF(ERROR, "The cells of a volume cannot be classified outside of a frame.");
    return;
  }
  auto pass =
    vtkWebGPU::ComputePassEncoder::Acquire(wgpuCommandEncoderBeginComputePass(encoder, nullptr));
  wgpuComputePassEncoderSetPipeline(pass, this->ClassificationPipeline);
  wgpuComputePassEncoderSetBindGroup(pass, 0, this->ClassificationBindGroup, 0, nullptr);
  wgpuComputePassEncoderDispatchWorkgroups(
    pass, std::min(groups, rowGroups), (groups + rowGroups - 1) / rowGroups, 1);
  wgpuComputePassEncoderEnd(pass);
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateResidency(
  vtkWebGPURenderWindow* window, vtkRenderer* renderer)
{
  this->Complete = true;
  if (this->WholeVolume)
  {
    this->UpdateWholeVolume(window);
    return;
  }

  std::size_t total = 0;
  for (const auto& grid : this->PageDimensions)
  {
    total += static_cast<std::size_t>(grid[0]) * grid[1] * grid[2];
  }
  total = std::max<std::size_t>(total, 1);

  // A volume whose data changed has to give its slots back: they are keyed by which volume asked
  // for them, not by what was in them, so nothing else would notice that they are now stale.
  for (const auto& contribution : this->Contributions)
  {
    if (contribution.BrickSource == nullptr)
    {
      continue;
    }
    auto& seen = this->BrickContent[contribution.BrickSource];
    if (seen != contribution.BrickTime)
    {
      this->Pool.Forget(contribution.BrickSource);
      seen = contribution.BrickTime;
    }
  }

  std::vector<PageEntry> table(total, PageEntry{ vtkWebGPUVolumeBrickPool::InvalidSlot, 0 });
  // The shader is told where a slot is rather than which one it is, so that it does not divide
  // by the pool's grid at every sample to find out. The pool is at most 2048 voxels a side and a
  // slot at least six, so ten bits an axis are enough.
  const std::uint32_t* slotGrid = this->Pool.GetSlotGrid();
  const auto placeOf = [slotGrid](std::uint32_t slot)
  {
    return (slot % slotGrid[0]) | (((slot / slotGrid[0]) % slotGrid[1]) << 10) |
      ((slot / (slotGrid[0] * slotGrid[1])) << 20);
  };

  vtkCamera* camera = renderer->GetActiveCamera();
  double eye[3];
  camera->GetPosition(eye);
  double frustum[24];
  camera->GetFrustumPlanes(renderer->GetTiledAspectRatio(), frustum);

  // What the rays are most likely to want, nearest first. A pool that cannot hold everything
  // therefore holds what is in front of the camera.
  //
  // A light that is followed through the volumes meets what the camera does not see as well, so
  // then the bricks that are out of sight are wanted too, after the ones in sight. Without them
  // what is out of sight would cast no shadow, and the lights would be followed again whenever
  // the camera turned a brick out of sight.
  const bool shadows = this->LightVolumeSize > 0;
  struct Candidate
  {
    bool Seen;
    double Distance;
    std::size_t Volume;
    std::uint32_t Page;
    int Brick[3];
  };
  std::vector<Candidate> wanted;
  wanted.reserve(total);

  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    const std::array<int, 3>& grid = this->PageDimensions[index];
    const std::vector<float>& carried = this->BrickOpacity[index];
    const double* matrix = this->VolumeMatrices[index].data();
    const int brickSize = this->Pool.GetBrickSize();

    double extent[3];
    for (int i = 0; i < 3; ++i)
    {
      extent[i] = std::max(contribution.Dimensions[i] - 1, 1);
    }
    // Half diagonal of one brick in world space, used as the radius of its bounding sphere.
    double radius = 0.0;
    for (int row = 0; row < 3; ++row)
    {
      double span = 0.0;
      for (int column = 0; column < 3; ++column)
      {
        span += std::abs(matrix[4 * row + column]) * brickSize / extent[column];
      }
      radius += span * span;
    }
    radius = 0.5 * std::sqrt(radius);

    for (int bz = 0; bz < grid[2]; ++bz)
    {
      for (int by = 0; by < grid[1]; ++by)
      {
        for (int bx = 0; bx < grid[0]; ++bx)
        {
          const std::uint32_t linear = static_cast<std::uint32_t>(
            (static_cast<std::size_t>(bz) * grid[1] + by) * grid[0] + bx);
          const int brick[3] = { bx, by, bz };
          // A brick the transfer functions map to nothing is never fetched, but only when the
          // pass may skip empty space: the intensity modes look at scalars, not at what the
          // transfer functions make of them.
          if (this->SkipEmptyBricks && linear < carried.size() &&
            carried[linear] <= this->EmptyThreshold)
          {
            continue;
          }

          double centre[3] = { 0.0, 0.0, 0.0 };
          for (int row = 0; row < 3; ++row)
          {
            centre[row] = matrix[4 * row + 3];
            for (int column = 0; column < 3; ++column)
            {
              const double texture = (brick[column] + 0.5) * brickSize / extent[column];
              centre[row] += matrix[4 * row + column] * texture;
            }
          }

          bool visible = true;
          for (int plane = 0; plane < 6 && visible; ++plane)
          {
            const double* p = frustum + 4 * plane;
            visible = p[0] * centre[0] + p[1] * centre[1] + p[2] * centre[2] + p[3] >= -radius;
          }
          if (!visible && !shadows)
          {
            continue;
          }

          const double dx = centre[0] - eye[0];
          const double dy = centre[1] - eye[1];
          const double dz = centre[2] - eye[2];
          wanted.push_back({ visible, dx * dx + dy * dy + dz * dz, index,
            this->PageOffsets[index] + linear, { bx, by, bz } });
        }
      }
    }
  }

  std::sort(wanted.begin(), wanted.end(), [](const Candidate& a, const Candidate& b)
    { return a.Seen != b.Seen ? a.Seen : a.Distance < b.Distance; });
  const std::size_t seen =
    static_cast<std::size_t>(std::find_if(wanted.begin(), wanted.end(),
                               [](const Candidate& candidate) { return !candidate.Seen; }) -
      wanted.begin());

  // Claim what is already there before anything is evicted, so that a pool which is merely full
  // keeps drawing the same bricks instead of trading them back and forth every frame.
  const auto claim = [&](std::size_t first, std::size_t last)
  {
    for (std::size_t at = first; at < last; ++at)
    {
      const Candidate& candidate = wanted[at];
      const auto& contribution = this->Contributions[candidate.Volume];
      const vtkWebGPUVolumeBrickPool::Key key{ contribution.BrickSource,
        candidate.Page - this->PageOffsets[candidate.Volume] };
      const std::uint32_t slot = this->Pool.Lookup(key);
      if (slot != vtkWebGPUVolumeBrickPool::InvalidSlot)
      {
        table[candidate.Page].Slot = placeOf(slot);
        table[candidate.Page].Flags |= PageResident;
      }
    }
  };
  // The bricks in sight claim theirs first and are given what they still want. Only then do the
  // ones out of sight claim what that left them, so that they never keep one in sight waiting.
  claim(0, seen);
  bool claimed = false;

  const int slotSize = this->Pool.GetSlotSize();
  const std::size_t voxels = static_cast<std::size_t>(slotSize) * slotSize * slotSize;
  int allowance = this->Self->GetMaximumBricksPerFrame();

  // Every brick is given its slot before any is read, so that the ones which land side by side in
  // the pool can be read side by side and sent in one write. A volume arriving is thousands of
  // bricks, and a write costs more than the voxels in it.
  struct Arrival
  {
    const Candidate* Wanted;
    std::uint32_t Slot;
  };
  std::vector<Arrival> arrivals;
  // Words, so that the voxels are aligned for whichever kind they turn out to be.
  std::vector<std::uint32_t> run;
  std::vector<unsigned char> maskBrick;
  std::vector<char> fetched;
  // A brick that could not be read hands its place in the frame to the next one wanted, so that
  // one which never can be does not keep the rest from arriving.
  std::size_t next = 0;
  while (allowance > 0 && next < wanted.size())
  {
    arrivals.clear();
    for (; next < wanted.size() && allowance > 0; ++next)
    {
      if (next == seen && !claimed)
      {
        claim(seen, wanted.size());
        claimed = true;
      }
      const Candidate& candidate = wanted[next];
      if ((table[candidate.Page].Flags & PageResident) != 0u)
      {
        continue;
      }

      const auto& contribution = this->Contributions[candidate.Volume];
      if (contribution.BrickSource == nullptr)
      {
        continue;
      }
      const vtkWebGPUVolumeBrickPool::Key key{ contribution.BrickSource,
        candidate.Page - this->PageOffsets[candidate.Volume] };
      const std::uint32_t slot = this->Pool.Allocate(key);
      if (slot == vtkWebGPUVolumeBrickPool::InvalidSlot)
      {
        // The pool is full of bricks this frame is already drawing. What is left arrives next
        // frame, once the ones behind the camera have aged out.
        this->Complete = false;
        continue;
      }
      arrivals.push_back({ &candidate, slot });
      --allowance;
    }
    std::sort(arrivals.begin(), arrivals.end(),
      [](const Arrival& a, const Arrival& b)
      {
        return a.Wanted->Volume != b.Wanted->Volume ? a.Wanted->Volume < b.Wanted->Volume
                                                    : a.Slot < b.Slot;
      });

    for (std::size_t first = 0; first < arrivals.size();)
    {
      const std::size_t volume = arrivals[first].Wanted->Volume;
      const std::uint32_t slot = arrivals[first].Slot;
      auto& contribution = this->Contributions[volume];

      // The bricks of this volume that follow one another along a row of the pool.
      const std::size_t limit =
        std::min<std::size_t>(this->Pool.SlotsLeftInRow(slot), arrivals.size() - first);
      std::size_t count = 1;
      while (count < limit && arrivals[first + count].Wanted->Volume == volume &&
        arrivals[first + count].Slot == slot + count)
      {
        ++count;
      }

      const std::size_t channels = static_cast<std::size_t>(contribution.PoolChannels);
      const std::size_t texel = channels *
        (contribution.BytePool       ? 1u
            : contribution.ShortPool ? 2u
                                     : 4u);
      run.resize((count * voxels * texel + 3) / 4);
      auto* destination = reinterpret_cast<unsigned char*>(run.data());
      // A row of the run is a row of each brick in turn.
      const int rowLength = static_cast<int>(count) * slotSize;

      fetched.assign(count, 0);
      bool any = false;
      for (std::size_t i = 0; i < count; ++i)
      {
        const Candidate& candidate = *arrivals[first + i].Wanted;
        if (contribution.BrickSource->FetchBrick(
              candidate.Brick, slotSize, destination + i * slotSize * texel, rowLength))
        {
          fetched[i] = 1;
          any = true;
        }
        else
        {
          // Its slot is filled with whatever the run held there, which nothing is told to read.
          this->Pool.Release(
            { contribution.BrickSource, candidate.Page - this->PageOffsets[volume] });
          this->Complete = false;
          ++allowance;
        }
      }
      if (any)
      {
        this->Pool.Upload(
          PoolKindOf(contribution), slot, destination, static_cast<std::uint32_t>(count));
      }

      for (std::size_t i = 0; i < count; ++i)
      {
        if (!fetched[i])
        {
          continue;
        }
        const Candidate& candidate = *arrivals[first + i].Wanted;
        const std::uint32_t place = arrivals[first + i].Slot;
        // What is hidden travels with the voxels, into the same slot of the mask pool.
        if (contribution.HasMask)
        {
          // Two bytes a voxel: whether it is hidden, and what label it carries.
          maskBrick.resize(voxels * 2);
          if (contribution.BrickSource->FetchMask(candidate.Brick, slotSize, maskBrick.data()))
          {
            this->Pool.Upload(vtkWebGPUVolumeBrickPool::Kind::Mask, place, maskBrick.data());
          }
        }
        table[candidate.Page].Slot = placeOf(place);
        table[candidate.Page].Flags |= PageResident;
        // Its cells were measured just now and are classified next frame, which changes the
        // picture.
        if (contribution.Streaming)
        {
          this->Complete = false;
        }
      }
      first += count;
    }
  }
  if (!claimed)
  {
    claim(seen, wanted.size());
  }
  // Whatever is still wanted when the frame has had its fill arrives in the ones that follow.
  for (; next < wanted.size(); ++next)
  {
    if ((table[wanted[next].Page].Flags & PageResident) == 0u &&
      this->Contributions[wanted[next].Volume].BrickSource != nullptr)
    {
      this->Complete = false;
    }
  }

  this->WritePageTable(window, table.data(), table.size());
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::WritePageTable(
  vtkWebGPURenderWindow* window, const void* table, std::size_t count)
{
  auto configuration = window->GetWGPUConfiguration();
  const std::size_t bytes = count * sizeof(PageEntry);
  if (this->PageBuffer == nullptr || this->PageBufferElements != count)
  {
    this->PageBuffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(
      bytes, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst, false, "VolumePages"));
    this->PageBufferElements = count;
    this->PageTable.clear();
    this->BindGroup = nullptr;
  }
  // The table is one entry per brick of every volume, which for a large volume is worth not
  // sending again when nothing moved.
  if (this->PageTable.size() != bytes || std::memcmp(this->PageTable.data(), table, bytes) != 0)
  {
    const auto* first = static_cast<const unsigned char*>(table);
    this->PageTable.assign(first, first + bytes);
    ++this->PageTableGeneration;
    configuration->WriteBuffer(this->PageBuffer, 0, table, bytes, "VolumePages");
  }
}

//------------------------------------------------------------------------------
int vtkWebGPUVolumeRayCastCoordinator::vtkInternals::LayoutBrickSize() const
{
  return this->WholeVolume ? WholeBrickSize : this->Pool.GetBrickSize();
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::WantsWholeVolume() const
{
  if (this->Contributions.size() != 1 || std::getenv("VTK_WEBGPU_VOLUME_NO_WHOLE_TEXTURE"))
  {
    return false;
  }
  const auto& contribution = this->Contributions.front();
  // A streamed volume is not all there to send, and what is hidden of a masked one is kept by
  // pool slot.
  if (contribution.BrickSource == nullptr || contribution.Streaming || contribution.HasMask)
  {
    return false;
  }
  // Counted in sixty four bits: a volume that does not fit is the one whose size a narrower
  // count would get wrong.
  std::uint64_t bytes = vtkWebGPUVolumeBrickPool::GetBytesPerVoxel(PoolKindOf(contribution));
  for (int axis = 0; axis < 3; ++axis)
  {
    const int size = contribution.Dimensions[axis];
    if (size < 1 || size > static_cast<int>(vtkWebGPUVolumeBrickPool::MaximumTextureDimension))
    {
      return false;
    }
    bytes *= static_cast<std::uint64_t>(size);
  }
  // The budget that would have bounded its bricks bounds the volume too. One that does not fit
  // is the pool's to page in.
  return bytes <= static_cast<std::uint64_t>(this->Self->GetBrickPoolSizeMB()) << 20;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ReleaseWholeVolume()
{
  this->WholeTexture = nullptr;
  this->WholeView = nullptr;
  this->WholeOwner = nullptr;
  this->WholeTime = 0;
  this->WholeFilled = false;
  this->BindGroup = nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateWholeVolume(
  vtkWebGPURenderWindow* window)
{
  const auto& contribution = this->Contributions.front();
  const auto kind = PoolKindOf(contribution);
  const int* dimensions = contribution.Dimensions;
  auto configuration = window->GetWGPUConfiguration();

  // The shader does not ask the table about a volume kept whole, but the binding has to hold
  // something, and what it holds is true.
  const PageEntry page{ 0, PageResident };
  this->WritePageTable(window, &page, 1);

  if (this->WholeTexture == nullptr || this->WholeOwner != contribution.BrickSource ||
    this->WholeKind != kind || !std::equal(dimensions, dimensions + 3, this->WholeDimensions))
  {
    this->ReleaseWholeVolume();
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeWhole", WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_3D;
    descriptor.size = { static_cast<std::uint32_t>(dimensions[0]),
      static_cast<std::uint32_t>(dimensions[1]), static_cast<std::uint32_t>(dimensions[2]) };
    descriptor.format = vtkWebGPUVolumeBrickPool::GetFormat(kind);
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    this->WholeTexture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_3D;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = 1;
    this->WholeView = vtkWebGPU::TextureView::Acquire(
      configuration->CreateView(this->WholeTexture, viewDescriptor));

    this->WholeOwner = contribution.BrickSource;
    this->WholeKind = kind;
    std::copy_n(dimensions, 3, this->WholeDimensions);
  }
  if (this->WholeFilled && this->WholeTime == contribution.BrickTime)
  {
    return;
  }

  // A few slices at a time, so that what the device holds on the way is not a second volume.
  const std::uint32_t bytesPerVoxel = vtkWebGPUVolumeBrickPool::GetBytesPerVoxel(kind);
  const std::size_t sliceBytes =
    static_cast<std::size_t>(dimensions[0]) * dimensions[1] * bytesPerVoxel;
  const int slab = static_cast<int>(std::clamp<std::size_t>(
    WholeWriteBytes / sliceBytes, 1, static_cast<std::size_t>(dimensions[2])));
  // Words, so that the voxels are aligned whatever they are, and not cleared: a volume that is
  // sent from where it lies never touches them.
  const std::unique_ptr<std::uint32_t[]> scratch(new std::uint32_t[(slab * sliceBytes + 3) / 4]);

  WGPUQueue queue = wgpuDeviceGetQueue(window->GetDevice());
  bool filled = true;
  for (int first = 0; first < dimensions[2] && filled; first += slab)
  {
    const int count = std::min(slab, dimensions[2] - first);
    const void* voxels = contribution.BrickSource->FetchSlices(first, count, scratch.get());
    if (voxels == nullptr)
    {
      filled = false;
      break;
    }
    WGPUTexelCopyTextureInfo destination = {};
    destination.texture = this->WholeTexture;
    destination.mipLevel = 0;
    destination.origin = { 0, 0, static_cast<std::uint32_t>(first) };
    destination.aspect = WGPUTextureAspect_All;

    WGPUTexelCopyBufferLayout layout = {};
    layout.offset = 0;
    layout.bytesPerRow = static_cast<std::uint32_t>(dimensions[0]) * bytesPerVoxel;
    layout.rowsPerImage = static_cast<std::uint32_t>(dimensions[1]);

    const WGPUExtent3D extent = { static_cast<std::uint32_t>(dimensions[0]),
      static_cast<std::uint32_t>(dimensions[1]), static_cast<std::uint32_t>(count) };
    wgpuQueueWriteTexture(queue, &destination, voxels, count * sliceBytes, &layout, &extent);
  }
  wgpuQueueRelease(queue);

  this->WholeFilled = filled;
  this->WholeTime = contribution.BrickTime;
  // Voxels that could not be had are asked for again next frame, and nothing is drawn of a
  // volume that is only partly there: UpdateBindGroup leaves the pass without its bindings.
  this->Complete = filled;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateDepthView(vtkWebGPURenderWindow* window)
{
  this->OpaqueDepthView = nullptr;
  this->DepthAvailable = false;

  auto depthTexture = window->GetDepthStencilTexture();
  if (depthTexture == nullptr)
  {
    return;
  }

  WGPUTextureViewDescriptor descriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "OpaqueDepth", WGPU_STRLEN };
  descriptor.aspect = WGPUTextureAspect_DepthOnly;
  descriptor.format = DepthOnlyFormat(window->GetDepthStencilFormat());
  descriptor.dimension = WGPUTextureViewDimension_2D;
  descriptor.baseMipLevel = 0;
  descriptor.mipLevelCount = 1;
  descriptor.baseArrayLayer = 0;
  descriptor.arrayLayerCount = 1;
  this->OpaqueDepthView = vtkWebGPU::TextureView::Acquire(
    window->GetWGPUConfiguration()->CreateView(depthTexture, descriptor));
  this->DepthAvailable = this->OpaqueDepthView != nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdatePropIds(vtkRenderer* renderer)
{
  // Hardware selection numbers props by where the renderer keeps them, and only the renderer can
  // say. Asking it per volume rather than caching keeps this right when props come and go.
  auto* wgpuRenderer = vtkWebGPURenderer::SafeDownCast(renderer);
  if (wgpuRenderer == nullptr)
  {
    return;
  }
  for (auto& contribution : this->Contributions)
  {
    contribution.PropId = 0;
    for (vtkTypeUInt32 id = 0; id < MaxPropsSearched; ++id)
    {
      vtkProp* prop = wgpuRenderer->GetPropWithId(id);
      if (prop == nullptr)
      {
        break;
      }
      if (prop == contribution.Volume)
      {
        contribution.PropId = id;
        break;
      }
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateTableLayout()
{
  // Every volume's pages and cells live in one table each, one volume after another.
  this->PageOffsets.assign(this->Contributions.size(), 0);
  this->CellOffsets.assign(this->Contributions.size(), 0);
  this->CellRangeOffsets.assign(this->Contributions.size(), 0);
  this->CellFunctions.assign(this->Contributions.size(), 0);
  this->PageDimensions.assign(this->Contributions.size(), { 0, 0, 0 });
  this->VolumeMatrices.assign(this->Contributions.size(), {});
  const int brickSize = this->LayoutBrickSize();
  std::uint32_t pageCursor = 0;
  std::uint32_t cellCursor = 0;
  std::uint32_t rangeCursor = 0;
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    std::array<int, 3>& grid = this->PageDimensions[index];
    for (int axis = 0; axis < 3; ++axis)
    {
      grid[axis] = std::max(1, (contribution.Dimensions[axis] - 1) / brickSize + 1);
    }
    this->PageOffsets[index] = pageCursor;
    pageCursor += static_cast<std::uint32_t>(grid[0]) * grid[1] * grid[2];

    const int* cellGrid = contribution.CellDimensions;
    this->CellOffsets[index] = cellCursor;
    const std::uint32_t cells = static_cast<std::uint32_t>(cellGrid[0]) * cellGrid[1] * cellGrid[2];
    cellCursor += cells;
    // A set of extremes for each opacity function the cells are held against.
    this->CellFunctions[index] = ClassificationFunctions(contribution);
    this->CellRangeOffsets[index] = rangeCursor;
    rangeCursor += cells * this->CellFunctions[index];
  }
  // The extremes of the cells are one binding, and a device only takes one so large. Past that
  // nothing is said of any cell, which draws the same picture without stepping over anything.
  if (static_cast<std::uint64_t>(rangeCursor) * 2 * sizeof(float) > this->StorageBindingLimit)
  {
    std::fill(this->CellFunctions.begin(), this->CellFunctions.end(), 0);
    std::fill(this->CellRangeOffsets.begin(), this->CellRangeOffsets.end(), 0);
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateUniforms(
  vtkWebGPURenderWindow* window, vtkRenderer* renderer)
{
  auto configuration = window->GetWGPUConfiguration();

  this->UpdatePropIds(renderer);

  // Check if volumes can overlap and if they all have the same blend mode
  int primaryBlendMode = 0;
  bool allSameBlendMode = this->AllBlendModesMatch(primaryBlendMode);
  bool hasOverlaps = this->VolumesCanOverlap();
  bool usePerVolumeBlend = false;

  if (!allSameBlendMode)
  {
    if (hasOverlaps)
    {
      // Error: overlapping volumes with different blend modes
      vtkErrorWithObjectMacro(
        this->Self, << "Overlapping volumes must use the same blend mode. "
                    << "The volumes in this renderer have intersecting bounding boxes "
                    << "but different blend modes. This is not supported.");
      return;
    }
    else
    {
      // Non-overlapping volumes can use different blend modes
      usePerVolumeBlend = true;
      vtkDebugWithObjectMacro(
        this->Self, << "Using per-volume blend modes (volumes do not overlap).");
      // Use first volume's blend mode for global setting (used as fallback)
      primaryBlendMode = this->Contributions.front().Mapper->GetBlendMode();
    }
  }

  // Get reference to primary mapper for settings that describe the march
  vtkWebGPUVolumeRayCastMapper* primary = this->Contributions.front().Mapper;

  vtkBoundingBox box;

  std::vector<VolumeParams> parameters(MaxVolumes);
  std::memset(parameters.data(), 0, parameters.size() * sizeof(VolumeParams));

  this->UpdateTableLayout();
  const int brickSize = this->LayoutBrickSize();

  bool interactive = false;
  double smallestStep = VTK_DOUBLE_MAX;
  double finestVoxel = VTK_DOUBLE_MAX;

  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const auto& contribution = this->Contributions[index];
    VolumeParams& params = parameters[index];
    vtkWebGPUVolumeRayCastMapper* mapper = contribution.Mapper;

    interactive = interactive || contribution.Volume->GetAllocatedRenderTime() < 1.0;

    vtkNew<vtkMatrix4x4> textureToIndex;
    vtkNew<vtkMatrix4x4> volumeMatrix;
    // One voxel is the sample distance vtkOpenGLGPUVolumeRayCastMapper settles on, which keeps
    // the two backends comparable. Adaptive sampling refines it from here.
    double step = PlaceVolume(contribution, textureToIndex, volumeMatrix, params);
    finestVoxel = std::min(finestVoxel, step);
    if (mapper->GetAutoAdjustSampleDistances() == 0 && mapper->GetSampleDistance() > 0.0f)
    {
      step = mapper->GetSampleDistance();
    }
    params.BaseStep = static_cast<float>(step);
    smallestStep = std::min(smallestStep, step);
    std::copy_n(volumeMatrix->GetData(), 16, this->VolumeMatrices[index].begin());

    // Grow the proxy box by the eight corners of this input.
    for (int corner = 0; corner < 8; ++corner)
    {
      const double point[4] = { static_cast<double>(corner & 1),
        static_cast<double>((corner >> 1) & 1), static_cast<double>((corner >> 2) & 1), 1.0 };
      double world[4];
      volumeMatrix->MultiplyPoint(point, world);
      box.AddPoint(world);
    }

    for (int i = 0; i < 3; ++i)
    {
      params.PageDimensions[i] = static_cast<float>(this->PageDimensions[index][i]);
    }
    params.PageOffset = this->PageOffsets[index];
    params.CellOffset = this->CellOffsets[index];
    // Independent components have a set of extremes each. Dependent ones have those of the last
    // alone, which is the one that carries the opacity.
    params.RangeOffset = NoRanges;
    if (this->CellFunctions[index] > 0)
    {
      const std::uint32_t cells = static_cast<std::uint32_t>(contribution.CellDimensions[0]) *
        contribution.CellDimensions[1] * contribution.CellDimensions[2];
      if (contribution.IndependentComponents)
      {
        params.RangeOffset = this->CellRangeOffsets[index] + cells * contribution.PrimaryComponent;
      }
      else if (contribution.PrimaryComponent == contribution.NumberOfComponents - 1)
      {
        params.RangeOffset = this->CellRangeOffsets[index];
      }
    }
    params.BrickSize = static_cast<float>(std::max(brickSize, 1));

    SetAppearance(contribution, primaryBlendMode, this->Self, params);
    SetCropping(contribution, textureToIndex, params);
    SetClipPlanes(contribution, this->Self, params);
  }

  double bounds[6];
  box.GetBounds(bounds);
  const double diagonal = box.GetDiagonalLength();

  // While the scene is being interacted with, cap how many samples a ray may take by spreading
  // them over the whole box instead of refusing to finish the frame.
  if (interactive && primary->GetAutoAdjustSampleDistances() != 0)
  {
    const double coarse = diagonal / primary->GetInteractiveMaximumNumberOfSamples();
    if (coarse > smallestStep)
    {
      const double factor = coarse / smallestStep;
      for (std::size_t index = 0; index < this->Contributions.size(); ++index)
      {
        parameters[index].BaseStep = static_cast<float>(parameters[index].BaseStep * factor);
      }
      smallestStep = coarse;
    }
  }

  GlobalUniforms globals;
  std::memset(&globals, 0, sizeof(globals));

  vtkNew<vtkMatrix4x4> inverseViewProjection;
  SetCamera(renderer, inverseViewProjection, globals);
  std::copy(
    std::begin(globals.Viewport), std::end(globals.Viewport), std::begin(this->ViewportRectangle));

  for (int i = 0; i < 3; ++i)
  {
    globals.BoundsMinimum[i] = static_cast<float>(bounds[2 * i]);
    globals.BoundsMaximum[i] = static_cast<float>(bounds[2 * i + 1]);
  }

  // The back faces of the proxy box stop covering every pixel once the near plane cuts into it,
  // so fall back to a full screen triangle when the two can meet.
  this->DrawFullScreen = NearPlaneReaches(inverseViewProjection, box, diagonal);

  globals.NumberOfVolumes = static_cast<std::uint32_t>(this->Contributions.size());
  globals.JitterScale = static_cast<float>(smallestStep);
  this->RenderToImage = primary->GetRenderToImage() != 0;
  globals.EmptyThreshold = static_cast<float>(primary->GetEmptySpaceOpacityThreshold());
  globals.BlendMode = static_cast<std::uint32_t>(primaryBlendMode);
  globals.MinimumStepFactor = static_cast<float>(primary->GetMinimumSampleDistanceFactor());
  globals.MaximumStepFactor = static_cast<float>(
    std::max(primary->GetMaximumSampleDistanceFactor(), primary->GetMinimumSampleDistanceFactor()));
  globals.MaximumSteps = static_cast<std::uint32_t>(
    std::clamp(2.5 * diagonal / std::max(smallestStep, 1.0e-9) + 32.0, 64.0, 10000.0));

  // Iso values belong to the property, and like the blend mode they describe the march rather
  // than one volume, so the primary input settles them.
  SetIsoValues(this->Contributions.front().Property, primaryBlendMode, this->Self, globals);

  // Window and level over the finished picture, as vtkGPUVolumeRayCastMapper defines them. Like
  // the blend mode this describes the pass, not one volume, so the primary input settles it.
  const double colorWindow =
    primary->GetFinalColorWindow() != 0.0 ? primary->GetFinalColorWindow() : 1.0;
  globals.LabelRows = static_cast<float>(std::max(this->LabelRows, 1));
  globals.FinalColorScale = static_cast<float>(1.0 / colorWindow);
  globals.FinalColorBias = static_cast<float>(0.5 - primary->GetFinalColorLevel() / colorWindow);

  double averageRange[2];
  primary->GetAverageIPScalarRange(averageRange);
  globals.AverageRangeMinimum = static_cast<float>(averageRange[0]);
  globals.AverageRangeMaximum = static_cast<float>(averageRange[1]);

  const std::uint32_t* slotGrid = this->Pool.GetSlotGrid();
  for (int i = 0; i < 3; ++i)
  {
    globals.PoolSlotGrid[i] = static_cast<float>(slotGrid[i]);
  }
  globals.PoolSlotSize = static_cast<float>(this->Pool.GetSlotSize());

  globals.Flags = 0;
  // A varying step bands where a fixed one would not, so adaptive sampling dithers its own start
  // whatever UseJittering says. An explicit sample distance is a request for that distance, so it
  // stands aside when the mapper has been told not to adjust it.
  const bool adaptiveSampling = primary->GetAdaptiveSampling() &&
    primaryBlendMode == vtkVolumeMapper::COMPOSITE_BLEND &&
    primary->GetAutoAdjustSampleDistances() != 0;
  if (primary->GetUseJittering() != 0 || adaptiveSampling)
  {
    globals.Flags |= FlagJitter;
  }
  // The intensity blend modes weigh every sample equally, so they only mean what they say when
  // the samples are evenly spaced.
  if (adaptiveSampling)
  {
    globals.Flags |= FlagAdaptive;
  }
  // What shows nothing can be stepped over at any sample distance. At one that was asked for,
  // the samples that remain are the ones that would have been taken anyway, and only what shows
  // nothing at all is left out, so that the picture is the one the distance was asked to give.
  if (primaryBlendMode == vtkVolumeMapper::COMPOSITE_BLEND && primary->GetEmptySpaceSkipping())
  {
    globals.Flags |= FlagSkipEmpty;
    if (!adaptiveSampling)
    {
      globals.EmptyThreshold = 0.0f;
    }
  }
  // Bricks that the transfer functions map to nothing are only left out of the pool when the
  // march is allowed to step over them anyway.
  this->SkipEmptyBricks = (globals.Flags & FlagSkipEmpty) != 0u;
  // The projections that keep the greatest or the least scalar of a ray have something of their
  // own to step over: whatever cannot hold a scalar beyond the one the ray already has. That is a
  // question about the scalars, so every brick is still wanted.
  if ((primaryBlendMode == vtkVolumeMapper::MAXIMUM_INTENSITY_BLEND ||
        primaryBlendMode == vtkVolumeMapper::MINIMUM_INTENSITY_BLEND) &&
    primary->GetEmptySpaceSkipping())
  {
    globals.Flags |= FlagSkipEmpty;
  }
  this->EmptyThreshold = globals.EmptyThreshold;
  if (this->RenderToImage && primary->GetClampDepthToBackface() != 0)
  {
    globals.Flags |= FlagClampDepthToBackface;
  }
  if (this->DrawFullScreen)
  {
    globals.Flags |= FlagFullScreen;
  }
  if (this->DepthAvailable)
  {
    globals.Flags |= FlagHasDepth;
  }
  if (usePerVolumeBlend)
  {
    globals.Flags |= FlagPerVolumeBlend;
  }

  SetLights(renderer, this->Self, globals);

  // The volumetric model of vtkGPUVolumeRayCastMapper: what is shaded and composited is lit by
  // what reaches it through everything that is composited. Unlike vtkOpenGLGPUVolumeRayCastMapper
  // it stays on while the scene is interacted with, since a light is followed through the volumes
  // once for the frame and not once for every sample.
  // Each mapper asks for the model and for a reach of its own.
  bool scatters = false;
  bool allComposited = true;
  bool allFollowed = true;
  double furthest = 0.0;
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    const std::uint32_t blendMode =
      usePerVolumeBlend ? parameters[index].BlendMode : globals.BlendMode;
    const bool composited =
      blendMode == static_cast<std::uint32_t>(vtkVolumeMapper::COMPOSITE_BLEND);
    allComposited = allComposited && composited;
    vtkWebGPUVolumeRayCastMapper* mapper = this->Contributions[index].Mapper;
    const double scattering = mapper->GetVolumetricScatteringBlending();
    if ((parameters[index].Flags & VolumeFlagShade) == 0u || !composited || scattering <= 0.0)
    {
      continue;
    }
    scatters = true;
    // Halved, as vtkOpenGLGPUVolumeRayCastMapper hands it to its shader.
    parameters[index].ScatteringBlend = static_cast<float>(scattering / 2.0);
    // From one sample to all the way across, on the curve vtkOpenGLGPUVolumeRayCastMapper has.
    const double reach = (smallestStep - diagonal) *
        std::pow(1.0 - static_cast<double>(mapper->GetGlobalIlluminationReach()), 0.33) +
      diagonal;
    parameters[index].ScatteringReach = static_cast<float>(reach);
    furthest = std::max(furthest, reach);
    allFollowed = allFollowed && mapper->GetGlobalIlluminationReach() >= 1.0f;
  }
  this->LightVolumeSize = 0;
  this->LightVolumeSlabs = 0;
  if (scatters)
  {
    globals.Flags |= FlagScattering;
    // One light volume serves the pass, so it holds the furthest reach. A volume that reaches
    // less far, and still further than the march follows itself, is given that one.
    globals.ScatteringReach = static_cast<float>(furthest);
    globals.NearLightLeast = static_cast<float>(smallestStep);
    const std::uint32_t size = SetLightVolumes(renderer, box, finestVoxel, globals);
    globals.LightVolumeStep = static_cast<float>(finestVoxel);
    // The default lighting shades from the camera, so its light gets to a sample the way the ray
    // does. Followed all the way, what is left of it there is what is left of the ray, which the
    // march knows without a light volume. A reach that stops short forgets what the ray went
    // through longer ago, which the march does not keep. A ray is also stopped by what is not
    // composited, an isosurface say, which casts no shadow, and it only starts at the near plane,
    // so every volume has to be composited and none may reach in front of that plane for the two
    // to be the same.
    bool alongRay = (globals.Flags & FlagDefaultLighting) != 0u && allComposited && allFollowed;
    if (alongRay)
    {
      vtkCamera* camera = renderer->GetActiveCamera();
      double position[3];
      double direction[3];
      camera->GetPosition(position);
      camera->GetDirectionOfProjection(direction);
      const double nearPlane = camera->GetClippingRange()[0];
      for (int corner = 0; corner < 8; ++corner)
      {
        double point[3];
        box.GetCorner(corner, point);
        vtkMath::Subtract(point, position, point);
        alongRay = alongRay && vtkMath::Dot(point, direction) >= nearPlane * (1.0 - 1.0e-6);
      }
    }
    if (alongRay)
    {
      globals.Flags |= FlagScatterAlongRay;
    }
    // The march follows the last of the way to a sample itself: a slice and a half, and no less
    // than one sample distance. A reach that ends within that, as that of the default does,
    // leaves nothing for a light volume to hold either.
    bool beyond = false;
    for (std::uint32_t index = 0; !alongRay && index < globals.NumberOfLights; ++index)
    {
      beyond = beyond ||
        furthest >
          std::max(NearLightSlices * globals.LightVolumes[index].SliceLength, smallestStep);
    }
    if (beyond)
    {
      this->LightVolumeSize = size;
      this->LightVolumeSlabs = (globals.NumberOfLights + LightsPerSlab - 1) / LightsPerSlab;
      globals.LightVolumeSlices = static_cast<float>(size);
    }
  }

  // The flags that follow the camera or the rest of the scene stay decisions the shader makes, so
  // that moving into a volume or adding a surface does not compile another pipeline.
  this->Specialization.VolumeCount = globals.NumberOfVolumes;
  this->Specialization.BlendMode = globals.BlendMode;
  this->Specialization.PassFeatures = globals.Flags | FlagFullScreen | FlagHasDepth;
  this->Specialization.VolumeFeatures = 0;
  this->Specialization.ComponentLimit = 1;
  this->Specialization.WholeVolume = this->WholeVolume;
  for (std::size_t index = 0; index < this->Contributions.size(); ++index)
  {
    this->Specialization.VolumeFeatures |= parameters[index].Flags;
    this->Specialization.PoolKind =
      (index == 0 || this->Specialization.PoolKind == parameters[index].PoolKind)
      ? parameters[index].PoolKind
      : PoolPerVolume;
    this->Specialization.ComponentLimit =
      std::max(this->Specialization.ComponentLimit, parameters[index].NumberOfComponents);
  }

  this->PassFlags = globals.Flags;
  if (this->GlobalUniformBuffer == nullptr)
  {
    this->GlobalUniformBuffer =
      vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(sizeof(GlobalUniforms),
        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "VolumeGlobals"));
    this->BindGroup = nullptr;
  }
  if (this->VolumeParamsBuffer == nullptr)
  {
    this->VolumeParamsBuffer =
      vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(MaxVolumes * sizeof(VolumeParams),
        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, false, "VolumeParams"));
    this->BindGroup = nullptr;
  }

  configuration->WriteBuffer(
    this->GlobalUniformBuffer, 0, &globals, sizeof(globals), "VolumeGlobals");
  configuration->WriteBuffer(this->VolumeParamsBuffer, 0, parameters.data(),
    parameters.size() * sizeof(VolumeParams), "VolumeParams");

  // What the light volume is made from, as far as it is known here: the lights, and everything
  // that says what the volumes are and where. The camera is left out, so that looking at the
  // volumes from somewhere else does not follow the lights through them again.
  this->LightVolumeState.clear();
  if (this->LightVolumeSize > 0)
  {
    const auto note = [this](const void* data, std::size_t bytes)
    {
      const auto* first = static_cast<const unsigned char*>(data);
      this->LightVolumeState.insert(this->LightVolumeState.end(), first, first + bytes);
    };
    const std::uint32_t flags = globals.Flags & (FlagSkipEmpty | FlagPerVolumeBlend);
    note(&globals.NumberOfLights, sizeof(globals.NumberOfLights));
    note(&flags, sizeof(flags));
    note(&globals.BlendMode, sizeof(globals.BlendMode));
    note(&globals.EmptyThreshold, sizeof(globals.EmptyThreshold));
    note(globals.PoolSlotGrid, sizeof(globals.PoolSlotGrid));
    note(&globals.PoolSlotSize, sizeof(globals.PoolSlotSize));
    note(&globals.LabelRows, sizeof(globals.LabelRows));
    note(&globals.ScatteringReach, sizeof(globals.ScatteringReach));
    note(&globals.LightVolumeSlices, sizeof(globals.LightVolumeSlices));
    note(&globals.LightVolumeStep, sizeof(globals.LightVolumeStep));
    note(globals.LightVolumes, sizeof(globals.LightVolumes));
    // What a volume makes of the light that reaches it shapes no shadow, and neither does a
    // reach of its own, since the light volume holds the furthest.
    std::vector<VolumeParams> casting = parameters;
    for (VolumeParams& params : casting)
    {
      params.Ambient = 0.0f;
      params.Diffuse = 0.0f;
      params.Specular = 0.0f;
      params.SpecularPower = 0.0f;
      params.PropId = 0u;
      params.ScatteringAnisotropy = 0.0f;
      params.ScatteringBlend = 0.0f;
      params.ScatteringReach = 0.0f;
    }
    note(casting.data(), casting.size() * sizeof(VolumeParams));
    this->Extinctions.resize(this->Contributions.size());
    for (std::size_t index = 0; index < this->Contributions.size(); ++index)
    {
      const auto& contribution = this->Contributions[index];
      // The content time moves with anything of the volume property, the colours included, so
      // the tables that hold an opacity are told apart by what is in them.
      ExtinctionState& extinction = this->Extinctions[index];
      if (extinction.Mapper != contribution.Mapper || extinction.Port != contribution.Port ||
        extinction.ContentTime != contribution.ContentTime)
      {
        extinction.Mapper = contribution.Mapper;
        extinction.Port = contribution.Port;
        extinction.ContentTime = contribution.ContentTime;
        std::uint64_t digest = 14695981039346656037ull;
        for (const std::vector<std::uint16_t>* table :
          { contribution.OpacityTable, contribution.GradientTable,
            contribution.Transfer2D ? contribution.Transfer2DTable : nullptr,
            contribution.LabelTable })
        {
          Digest(digest, table);
        }
        extinction.Digest = digest;
      }
      note(&contribution.Mapper, sizeof(contribution.Mapper));
      note(&contribution.Port, sizeof(contribution.Port));
      note(&extinction.Digest, sizeof(extinction.Digest));
      note(&contribution.BrickTime, sizeof(contribution.BrickTime));
      note(&contribution.CellsTime, sizeof(contribution.CellsTime));
    }
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateLightTextures(
  vtkWebGPURenderWindow* window)
{
  auto configuration = window->GetWGPUConfiguration();
  const auto create = [configuration](const char* label, std::uint32_t side, std::uint32_t depth,
                        vtkWebGPU::Texture& texture, vtkWebGPU::TextureView& view)
  {
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_3D;
    descriptor.size = { side, side, depth };
    descriptor.format = LightVolumeFormat;
    descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    texture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = descriptor.format;
    viewDescriptor.dimension = WGPUTextureViewDimension_3D;
    viewDescriptor.baseMipLevel = 0;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.baseArrayLayer = 0;
    viewDescriptor.arrayLayerCount = 1;
    view = vtkWebGPU::TextureView::Acquire(configuration->CreateView(texture, viewDescriptor));
  };
  // A binding cannot be left empty, and no pass may write the texture it reads, so whichever of
  // the two bindings of the light volume a pass has no use for holds this instead.
  if (this->LightStandIn == nullptr)
  {
    create("VolumeLightStandIn", 1, 1, this->LightStandIn, this->LightStandInView);
  }
  if (this->LightVolumeSize == 0)
  {
    this->LightTexture = nullptr;
    this->LightView = nullptr;
    this->LightVolumeBuilt.clear();
    return;
  }
  const std::uint32_t depth = this->LightVolumeSize * this->LightVolumeSlabs;
  if (this->LightTexture == nullptr || this->LightTextureSize[0] != this->LightVolumeSize ||
    this->LightTextureSize[1] != depth)
  {
    create("VolumeLight", this->LightVolumeSize, depth, this->LightTexture, this->LightView);
    this->LightTextureSize[0] = this->LightVolumeSize;
    this->LightTextureSize[1] = depth;
    this->LightVolumeBuilt.clear();
  }
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateBindGroup(vtkWebGPURenderWindow* window)
{
  auto device = window->GetDevice();
  this->UpdateLightTextures(window);

  if (this->BindGroupLayout == nullptr)
  {
    std::vector<WGPUBindGroupLayoutEntry> entries(19, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT);

    entries[0].binding = 0;
    entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[0].buffer.type = WGPUBufferBindingType_Uniform;

    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].buffer.type = WGPUBufferBindingType_Uniform;

    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Fragment;
    entries[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;

    for (int i = 3; i <= 4; ++i)
    {
      entries[i].binding = static_cast<std::uint32_t>(i);
      entries[i].visibility = WGPUShaderStage_Fragment;
      entries[i].texture.sampleType = WGPUTextureSampleType_Float;
      entries[i].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    }

    entries[6].binding = 6;
    entries[6].visibility = WGPUShaderStage_Fragment;
    entries[6].sampler.type = WGPUSamplerBindingType_Filtering;

    entries[7].binding = 7;
    entries[7].visibility = WGPUShaderStage_Fragment;
    entries[7].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[7].texture.viewDimension = WGPUTextureViewDimension_2D;

    // One pool per way of storing scalars: one and four channels, eight bit and float, and one
    // channel of sixteen bit integers. The
    // number of volumes a pass can hold is therefore not a number of texture bindings.
    for (int i : { 8, 9, 11, 12, 17 })
    {
      entries[i].binding = static_cast<std::uint32_t>(i);
      entries[i].visibility = WGPUShaderStage_Fragment;
      entries[i].texture.sampleType = WGPUTextureSampleType_Float;
      entries[i].texture.viewDimension = WGPUTextureViewDimension_3D;
    }

    // What is hidden is read a voxel at a time, never filtered.
    entries[13].binding = 13;
    entries[13].visibility = WGPUShaderStage_Fragment;
    entries[13].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[13].texture.viewDimension = WGPUTextureViewDimension_3D;

    entries[10].binding = 10;
    entries[10].visibility = WGPUShaderStage_Fragment;
    entries[10].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;

    entries[16].binding = 16;
    entries[16].visibility = WGPUShaderStage_Fragment;
    entries[16].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;

    entries[14].binding = 14;
    entries[14].visibility = WGPUShaderStage_Fragment;
    entries[14].texture.sampleType = WGPUTextureSampleType_Float;
    entries[14].texture.viewDimension = WGPUTextureViewDimension_2DArray;

    entries[15].binding = 15;
    entries[15].visibility = WGPUShaderStage_Fragment;
    entries[15].texture.sampleType = WGPUTextureSampleType_Float;
    entries[15].texture.viewDimension = WGPUTextureViewDimension_2DArray;

    // The light pass reads the volumes as the march does, from a compute stage.
    for (auto& entry : entries)
    {
      entry.visibility |= WGPUShaderStage_Compute;
    }

    // The light volume, as the march reads it and as the light pass writes it. With it the
    // fragment stage samples twelve textures, which leaves four of the sixteen every device has
    // to the types of a shader property.
    entries[5].binding = 5;
    entries[5].visibility = WGPUShaderStage_Fragment;
    entries[5].texture.sampleType = WGPUTextureSampleType_Float;
    entries[5].texture.viewDimension = WGPUTextureViewDimension_3D;

    entries[18].binding = 18;
    entries[18].visibility = WGPUShaderStage_Compute;
    entries[18].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
    entries[18].storageTexture.format = LightVolumeFormat;
    entries[18].storageTexture.viewDimension = WGPUTextureViewDimension_3D;

    WGPUBindGroupLayoutDescriptor descriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeRayCastBindGroupLayout", WGPU_STRLEN };
    descriptor.entryCount = static_cast<std::uint32_t>(entries.size());
    descriptor.entries = entries.data();
    this->BindGroupLayout =
      vtkWebGPU::BindGroupLayout::Acquire(wgpuDeviceCreateBindGroupLayout(device, &descriptor));
  }

  if (!this->DepthAvailable || this->PageBuffer == nullptr || this->CellBuffer == nullptr ||
    this->CellRangeBuffer == nullptr || (this->WholeVolume && !this->WholeFilled))
  {
    // A binding cannot be left empty, so there is nothing to draw into either.
    this->BindGroup = nullptr;
    this->LightBindGroup = nullptr;
    return;
  }

  std::vector<WGPUBindGroupEntry> entries(19, WGPU_BIND_GROUP_ENTRY_INIT);
  // A volume kept whole is read through the binding its bricks would have been.
  const auto poolView = [this](vtkWebGPUVolumeBrickPool::Kind kind) -> WGPUTextureView
  {
    return this->WholeVolume && this->WholeView != nullptr && this->WholeKind == kind
      ? this->WholeView.Get()
      : this->Pool.GetView(kind);
  };

  entries[0].binding = 0;
  entries[0].buffer = this->GlobalUniformBuffer;
  entries[0].size = sizeof(GlobalUniforms);

  entries[1].binding = 1;
  entries[1].buffer = this->VolumeParamsBuffer;
  entries[1].size = MaxVolumes * sizeof(VolumeParams);

  entries[2].binding = 2;
  entries[2].buffer = this->PageBuffer;
  entries[2].size = this->PageBufferElements * sizeof(PageEntry);

  entries[3].binding = 3;
  entries[3].textureView = this->ColorTransferFunctionsView;
  entries[4].binding = 4;
  entries[4].textureView = this->OpacityTransferFunctionsView;
  entries[6].binding = 6;
  entries[6].sampler = this->TransferFunctionSampler;

  entries[7].binding = 7;
  entries[7].textureView = this->OpaqueDepthView;

  entries[8].binding = 8;
  entries[8].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::Byte);
  entries[9].binding = 9;
  entries[9].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::Float);

  entries[10].binding = 10;
  entries[10].buffer = this->CellBuffer;
  entries[10].size = this->CellBufferElements * 2 * sizeof(float);

  entries[16].binding = 16;
  entries[16].buffer = this->CellRangeBuffer;
  entries[16].size = this->CellRangeElements * 2 * sizeof(float);

  entries[11].binding = 11;
  entries[11].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::ByteRGBA);
  entries[12].binding = 12;
  entries[12].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::FloatRGBA);
  entries[13].binding = 13;
  entries[13].textureView = this->Pool.GetView(vtkWebGPUVolumeBrickPool::Kind::Mask);
  entries[17].binding = 17;
  entries[17].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::Short);

  // A binding cannot be left empty, so a pass with no two dimensional function still binds the
  // one dimensional colours in its place; nothing reads them there.
  entries[14].binding = 14;
  entries[14].textureView = this->Transfer2DFunctionsView != nullptr
    ? this->Transfer2DFunctionsView.Get()
    : this->ColorTransferFunctionsView.Get();

  entries[15].binding = 15;
  entries[15].textureView = this->LabelTransferFunctionsView != nullptr
    ? this->LabelTransferFunctionsView.Get()
    : this->ColorTransferFunctionsView.Get();

  // The march reads the light volume and writes nothing, so the stand in is what it would have
  // written. When nothing scatters it reads nothing either, and any texture that can be filtered
  // will do.
  entries[5].binding = 5;
  entries[5].textureView = this->LightView != nullptr
    ? this->LightView.Get()
    : poolView(vtkWebGPUVolumeBrickPool::Kind::Byte);
  entries[18].binding = 18;
  entries[18].textureView = this->LightStandInView;

  WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "VolumeRayCastBindGroup", WGPU_STRLEN };
  descriptor.layout = this->BindGroupLayout;
  descriptor.entryCount = static_cast<std::uint32_t>(entries.size());
  descriptor.entries = entries.data();
  this->BindGroup = vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(device, &descriptor));

  this->LightBindGroup = nullptr;
  if (this->LightView != nullptr)
  {
    // The light pass writes the light volume and reads the rest.
    entries[5].textureView = poolView(vtkWebGPUVolumeBrickPool::Kind::Byte);
    entries[18].textureView = this->LightView;
    descriptor.label = WGPUStringView{ "VolumeLightBindGroup", WGPU_STRLEN };
    this->LightBindGroup =
      vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(device, &descriptor));
  }
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UsesSlang() const
{
  bool useSlang = vtkWebGPUShaderProperty::GetGlobalUseSlang();
  for (const auto& contribution : this->Contributions)
  {
    auto* property = contribution.Volume
      ? vtkWebGPUShaderProperty::SafeDownCast(contribution.Volume->GetShaderProperty())
      : nullptr;
    useSlang = useSlang || (property && property->HasSlang());
  }
  return useSlang;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ReleaseSlangHooks()
{
  this->SlangRayCast = nullptr;
  this->SlangHooks.Release();
  this->SlangHookProperty = nullptr;
  this->SlangHookBindGroupLayout = nullptr;
  this->SlangHookBindGroup = nullptr;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateSlangRayCast(
  vtkWebGPURenderWindow* window, vtkRenderer* renderer)
{
  this->SlangRayCast = nullptr;
  if (!this->UsesSlang())
  {
    // No volume selects anything in this frame, so what was reported and warned of before it is
    // told again when it is selected again.
    this->ReleaseSlangHooks();
    this->SlangRayCastError.clear();
    this->SlangRayCastErrorReporter = nullptr;
    this->SlangConflictReporter = nullptr;
    this->SlangIgnoredSelections.clear();
    return;
  }

  // One program draws every volume of the pass, so the types of the first volume that selects
  // one the ray caster takes shade all of them. A hook tells the volumes apart by
  // VolumeSample::volume. What goes wrong with those types is reported by that volume's mapper.
  // A type for an interface that the ray caster does not take is ignored, which the mapper of
  // the volume that selects it warns of: once for as long as the volume is drawn with it.
  vtkWebGPUShaderProperty* customized = nullptr;
  vtkObject* reporter = this->Self;
  std::set<std::pair<const void*, std::string>> ignoredSelections;
  std::string customization;
  bool conflict = false;
  for (const auto& contribution : this->Contributions)
  {
    auto* property = contribution.Volume
      ? vtkWebGPUShaderProperty::SafeDownCast(contribution.Volume->GetShaderProperty())
      : nullptr;
    std::string ignored;
    for (int i = 0; property && i < property->GetNumberOfSlangSpecializations(); ++i)
    {
      const char* name = property->GetNthSlangSpecializationInterface(i);
      if (vtkWebGPUSlangInternals::TakesSpecialization(SlangRayCastSource(), name))
      {
        continue;
      }
      const std::string selection =
        std::string(name) + " = " + property->GetNthSlangSpecializationType(i);
      const std::pair<const void*, std::string> selecting(contribution.Mapper, selection);
      if (ignoredSelections.insert(selecting).second &&
        this->SlangIgnoredSelections.count(selecting) == 0)
      {
        ignored += (ignored.empty() ? "" : ", ") + selection;
      }
    }
    if (!ignored.empty())
    {
      vtkWarningWithObjectMacro(contribution.Mapper,
        << "Ignoring Slang specializations that the volume ray caster does not take: " << ignored
        << ".");
    }
    const std::string selected = SlangCustomization(property);
    if (selected.empty())
    {
      continue;
    }
    if (customized == nullptr)
    {
      customized = property;
      customization = selected;
      reporter = contribution.Mapper;
    }
    else if (property != customized && selected != customization)
    {
      conflict = true;
    }
  }
  // The first volume's mapper warns, and another one does when its volume becomes the first.
  if (conflict && reporter != this->SlangConflictReporter)
  {
    vtkWarningWithObjectMacro(reporter,
      << "The volumes drawn together select different Slang types. One program draws them all, "
         "so the types of the first volume are used for every one of them.");
  }
  this->SlangConflictReporter = conflict ? reporter : nullptr;
  this->SlangIgnoredSelections = std::move(ignoredSelections);

  // Imported files are not watched, so a property with search paths compiles again whenever it
  // is modified.
  const auto compile = [this](vtkWebGPUShaderProperty* selecting, const std::string& selection)
  {
    const std::string kind = this->RenderToImage ? "image\n" : "window\n";
    const bool watched = selecting != nullptr && selecting->GetNumberOfSlangSearchPaths() > 0;
    const std::string modified = "\nmodified ";
    const std::string key =
      kind + selection + (watched ? modified + std::to_string(selecting->GetMTime()) : "");
    auto found = this->SlangRayCastPrograms.find(key);
    if (found == this->SlangRayCastPrograms.end())
    {
      // What a property with search paths compiled to before it was modified is not asked for
      // again, since its key holds a time that the property has left behind, and neither is what
      // one that is gone compiled to. Another property that selects the same keeps its own
      // program.
      for (auto it = this->SlangRayCastPrograms.begin(); it != this->SlangRayCastPrograms.end();)
      {
        const SlangRayCastProgram& other = it->second;
        const bool stale = other.Watches &&
          (other.Watched.GetPointer() == nullptr || other.Watched->GetMTime() != other.WatchedTime);
        if (!stale)
        {
          ++it;
          continue;
        }
        const auto retire = [&other](auto& pipelines)
        {
          for (auto pipeline = pipelines.begin(); pipeline != pipelines.end();)
          {
            pipeline = pipeline->first.SlangProgram == &other ? pipelines.erase(pipeline)
                                                              : std::next(pipeline);
          }
        };
        retire(this->Pipelines);
        retire(this->SlangRejectedPipelines);
        retire(this->LightPipelines);
        this->LightModules.erase(&other);
        this->ShaderModules.erase(std::pair<const void*, bool>(&other, false));
        this->ShaderModules.erase(std::pair<const void*, bool>(&other, true));
        it = this->SlangRayCastPrograms.erase(it);
      }
      vtkSlangShaderManager::StringPairs defines;
      if (this->RenderToImage)
      {
        defines.emplace_back("VTK_RENDER_TO_IMAGE", "1");
      }
      if (selecting != nullptr)
      {
        defines.emplace_back("VTK_VOLUME_HOOKS_SELECTED", "1");
      }
      SlangRayCastProgram program;
      if (watched)
      {
        program.Watches = true;
        program.Watched = selecting;
        program.WatchedTime = selecting->GetMTime();
      }
      std::string error;
      std::string customizationError;
      if (!vtkWebGPUSlangInternals::Compile(SlangRayCastSource(), selecting, defines, program.WGSL,
            program.Parameters, error, "VolumeRayCast", &customizationError))
      {
        program.WGSL.clear();
        program.Parameters = {};
        if (SlangVolumeModuleDiffers())
        {
          error = "SlangKit's slangkit_volume module is not interface version " +
            std::to_string(SlangVolumeInterfaceVersion) + " at revision " +
            std::to_string(SlangVolumeInterfaceRevision) + " or newer, which the ray caster needs";
        }
        program.Error = error + "; using the WGSL shaders.";
      }
      else if (!customizationError.empty())
      {
        // The types did not compile, so this is the program of the default ones: compiled as
        // theirs, without the define that says a type is selected.
        vtkSlangShaderManager::StringPairs plain;
        if (this->RenderToImage)
        {
          plain.emplace_back("VTK_RENDER_TO_IMAGE", "1");
        }
        if (!vtkWebGPUSlangInternals::Compile(SlangRayCastSource(), nullptr, plain, program.WGSL,
              program.Parameters, error, "VolumeRayCast"))
        {
          program.WGSL.clear();
          program.Parameters = {};
        }
        program.Error = customizationError + "; using the program's default types.";
      }
      else
      {
        program.Selected = selecting != nullptr;
      }
      found = this->SlangRayCastPrograms.emplace(key, std::move(program)).first;
    }
    return found;
  };
  // A bind group that WebGPU turned down is tried again when the property or one of its
  // textures has changed since.
  if (!this->SlangBindingRejection.empty() &&
    (customized == nullptr || customized != this->SlangBindingRejectedProperty ||
      SlangBindingTime(renderer, customized) != this->SlangBindingRejectedTime))
  {
    this->SlangBindingRejection.clear();
  }
  auto found = compile(customized, customization);
  std::string rejection;
  if (customized != nullptr && !found->second.WGSL.empty())
  {
    // Slang took the types and WebGPU did not take the WGSL it wrote for them, the pipeline of
    // that WGSL with what the property binds to their fields, or the bind group of those.
    const std::string* pipeline =
      this->SlangPipelineRejection(window, renderer, found->second, customized);
    if (!found->second.Rejection.empty())
    {
      rejection =
        "WebGPU does not take the WGSL of the selected types:\n" + found->second.Rejection;
    }
    else if (pipeline != nullptr)
    {
      rejection = "WebGPU does not take the pipeline of the selected types:\n" + *pipeline;
    }
    else if (!this->SlangBindingRejection.empty())
    {
      rejection = "WebGPU does not take what is bound to the fields of the selected types:\n" +
        this->SlangBindingRejection;
    }
    if (!rejection.empty())
    {
      rejection += "; using the program's default types.";
      customized = nullptr;
      found = compile(nullptr, std::string());
    }
  }
  const SlangRayCastProgram& program = found->second;
  std::string turnedDown = program.Rejection;
  if (customized == nullptr && turnedDown.empty() && !program.WGSL.empty())
  {
    if (const std::string* pipeline =
          this->SlangPipelineRejection(window, renderer, program, nullptr))
    {
      turnedDown = *pipeline;
    }
  }
  const bool unusable = program.WGSL.empty() || !turnedDown.empty();
  if (rejection.empty())
  {
    rejection = turnedDown.empty() ? program.Error
                                   : "WebGPU does not take the WGSL of the Slang ray caster:\n" +
        turnedDown + "; using the WGSL shaders.";
  }
  // The mapper of the volume whose types are used reports what goes wrong with them: once, and
  // another mapper does again when its volume takes over with the same types.
  if (rejection != this->SlangRayCastError ||
    (!rejection.empty() && reporter != this->SlangRayCastErrorReporter))
  {
    if (!rejection.empty())
    {
      vtkErrorWithObjectMacro(reporter, << "Slang shading for VolumeRayCast: " << rejection);
    }
    this->SlangRayCastError = rejection;
    this->SlangRayCastErrorReporter = reporter;
  }
  if (unusable)
  {
    this->ReleaseSlangHooks();
    return;
  }

  auto* configuration = window->GetWGPUConfiguration();
  if (program.Parameters != this->SlangHooks.Plan)
  {
    this->ReleaseSlangHooks();
    this->SlangHooks.Plan = program.Parameters;
    this->SlangHooks.CreateBuffers(configuration, "VolumeRayCast");
  }
  const bool hasFields =
    !this->SlangHooks.Plan.Blocks.empty() || !this->SlangHooks.Plan.Resources.empty();
  const bool texturesChanged =
    this->SlangHooks.UpdateTextures(renderer, customized, nullptr, reporter);
  if (!this->SlangHooks.TextureProblems.empty())
  {
    // A texture that a field needs is missing, so the frame is drawn with the WGSL shaders.
    return;
  }
  if (hasFields && (texturesChanged || this->SlangHookBindGroup == nullptr))
  {
    WGPUDevice device = window->GetDevice();
    wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
    std::vector<WGPUBindGroupLayoutEntry> layoutEntries;
    this->SlangHooks.AppendLayoutEntries(layoutEntries, SlangHookStages);
    WGPUBindGroupLayoutDescriptor layoutDescriptor = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    layoutDescriptor.label = WGPUStringView{ "VolumeRayCastSlangBindGroupLayout", WGPU_STRLEN };
    layoutDescriptor.entryCount = static_cast<std::uint32_t>(layoutEntries.size());
    layoutDescriptor.entries = layoutEntries.data();
    this->SlangHookBindGroupLayout = vtkWebGPU::BindGroupLayout::Acquire(
      wgpuDeviceCreateBindGroupLayout(device, &layoutDescriptor));

    std::vector<WGPUBindGroupEntry> entries;
    this->SlangHooks.AppendBindGroupEntries(entries);
    WGPUBindGroupDescriptor descriptor = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeRayCastSlangBindGroup", WGPU_STRLEN };
    descriptor.layout = this->SlangHookBindGroupLayout;
    descriptor.entryCount = static_cast<std::uint32_t>(entries.size());
    descriptor.entries = entries.data();
    this->SlangHookBindGroup =
      vtkWebGPU::BindGroup::Acquire(wgpuDeviceCreateBindGroup(device, &descriptor));
    const std::string unbound = PopValidationScope(window);
    if (!unbound.empty())
    {
      // The types have more fields than WebGPU binds, or a texture is not of the kind its field
      // declares: draw without the types until the property or what its textures bind changes.
      if (customized != nullptr)
      {
        this->SlangBindingRejection = unbound;
        this->SlangBindingRejectedProperty = customized;
        this->SlangBindingRejectedTime = SlangBindingTime(renderer, customized);
      }
      else
      {
        program.Rejection = unbound;
      }
      this->ReleaseSlangHooks();
      this->UpdateSlangRayCast(window, renderer);
      return;
    }
  }
  // The values uploaded are those of one property. Another one that selects the same types takes
  // over the same buffers, with values that may be older than the last upload.
  if (customized != this->SlangHookProperty)
  {
    this->SlangHookProperty = customized;
    this->SlangHooks.LastUploaded = vtkTimeStamp();
  }
  this->SlangHooks.Upload(configuration, customized, reporter);
  // The light pass of the same types, compiled when a frame first has a light to follow. What
  // goes wrong with it is told when the pass is recorded, and leaves the types to draw.
  if (this->LightVolumeSize > 0 && !program.LightTried)
  {
    program.LightTried = true;
    vtkSlangShaderManager::StringPairs defines;
    if (program.Selected)
    {
      defines.emplace_back("VTK_VOLUME_HOOKS_SELECTED", "1");
    }
    vtkWebGPUSlangInternals::Parameters fields;
    std::string error;
    if (!vtkWebGPUSlangInternals::Compile(SlangLightPassSource(),
          program.Selected ? customized : nullptr, defines, program.LightWGSL, fields, error,
          "VolumeLightPass"))
    {
      program.LightWGSL.clear();
      program.LightError = "Slang does not compile the light pass:\n" + error;
    }
  }
  this->SlangRayCast = &program;
}

//------------------------------------------------------------------------------
vtkWebGPUVolumeRayCastCoordinator::vtkInternals::PipelineKey
vtkWebGPUVolumeRayCastCoordinator::vtkInternals::MakePipelineKey(vtkWebGPURenderWindow* window,
  const SlangRayCastProgram* program, const std::string& hookLayout) const
{
  // The pass draws into the renderer's offscreen attachment, not into the surface; the two
  // formats differ and a pipeline built for the wrong one invalidates the command buffer.
  PipelineKey key = this->Specialization;
  key.ColorFormat = window->GetOffscreenColorTextureFormat();
  key.RenderToImage = this->RenderToImage;
  key.SlangProgram = program;
  if (program != nullptr)
  {
    key.SlangHookLayout = hookLayout;
  }
  return key;
}

//------------------------------------------------------------------------------
const std::string* vtkWebGPUVolumeRayCastCoordinator::vtkInternals::SlangPipelineRejection(
  vtkWebGPURenderWindow* window, vtkRenderer* renderer, const SlangRayCastProgram& program,
  vtkWebGPUShaderProperty* property)
{
  // Only a program that had a pipeline turned down has one to look for.
  if (std::none_of(this->SlangRejectedPipelines.begin(), this->SlangRejectedPipelines.end(),
        [&program](const std::pair<const PipelineKey, std::string>& rejected)
        { return rejected.first.SlangProgram == &program; }))
  {
    return nullptr;
  }
  // The layout of the fields is worked out as it is for the bind group, without making one.
  vtkWebGPUSlangParameterBlocks fields;
  fields.Plan = program.Parameters;
  fields.UpdateTextures(renderer, property, nullptr, nullptr);
  std::vector<WGPUBindGroupLayoutEntry> entries;
  fields.AppendLayoutEntries(entries, SlangHookStages);
  const auto found = this->SlangRejectedPipelines.find(
    this->MakePipelineKey(window, &program, fields.LayoutSignature));
  return found == this->SlangRejectedPipelines.end() ? nullptr : &found->second;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::EnsurePipeline(vtkWebGPURenderWindow* window)
{
  const PipelineKey key = this->MakePipelineKey(window, this->SlangRayCast,
    this->SlangHookBindGroup != nullptr ? this->SlangHooks.LayoutSignature : std::string());
  const WGPUTextureFormat colorFormat = key.ColorFormat;
  this->PipelineColorFormat = colorFormat;
  const auto found = this->Pipelines.find(key);
  if (found != this->Pipelines.end())
  {
    this->Pipeline = found->second;
    return true;
  }

  auto device = window->GetDevice();
  // The second fragment output is the selection ids normally and the first hit depth when the
  // volume is being drawn into an image, so the shader is finished off here rather than branched
  // at runtime: the two write different types to the same location.
  std::string source = reinterpret_cast<const char*>(VolumeRayCast);
  const std::string secondDef = this->RenderToImage ? "  @location(1) first_hit_depth: vec4<f32>,"
                                                    : "  @location(1) ids: vec4<u32>,";
  const std::string secondWrite = this->RenderToImage
    ? "  out.first_hit_depth = vec4<f32>(firstHitDepth(near_point, ray_direction, seen_t,\n"
      "    seen_any), 0.0, 0.0, 1.0);"
    : "  out.ids = selectionIds(select(seen_volume, id_volume, id_found),\n"
      "    select(seen_coord, id_coord, id_found), id_found || seen_any);";
  vtkWebGPUVolumeReplace(source, "//VTK::FragmentOutput::SecondDef", secondDef);
  vtkWebGPUVolumeReplace(source, "//VTK::FragmentOutput::SecondWrite", secondWrite);
  source = window->PreprocessShaderSource(source);
  const bool slangSource = this->SlangRayCast != nullptr;
  if (slangSource)
  {
    source = this->SlangRayCast->WGSL;
  }

  WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
  wgsl.code = vtkWebGPUMakeStringView(source);
  WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
  moduleDescriptor.label = WGPUStringView{ "VolumeRayCast", WGPU_STRLEN };
  moduleDescriptor.nextInChain = &wgsl.chain;
  // A pipeline that WebGPU turns down draws nothing, so one built from Slang is created inside
  // validation error scopes, and the caller draws with another program when it is turned down.
  // WGSL that is turned down is so for every pipeline of the program. A pipeline is turned down
  // for what is bound to the fields too, so another one of the same program is still tried.
  if (slangSource)
  {
    wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
  }
  auto shaderModule =
    vtkWebGPU::ShaderModule::Acquire(wgpuDeviceCreateShaderModule(device, &moduleDescriptor));
  if (slangSource)
  {
    const std::string rejection = PopValidationScope(window);
    if (!rejection.empty())
    {
      this->SlangRayCast->Rejection = rejection;
      return false;
    }
    wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
  }
  // The light pass of the WGSL shaders is another entry point of the same module.
  this->ShaderModules[std::pair<const void*, bool>(this->SlangRayCast, this->RenderToImage)] =
    shaderModule;
  // The shader writes premultiplied color, so source over is a plain add.
  WGPUBlendComponent blend = WGPU_BLEND_COMPONENT_INIT;
  blend.srcFactor = WGPUBlendFactor_One;
  blend.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  blend.operation = WGPUBlendOperation_Add;
  WGPUBlendState blendState = WGPU_BLEND_STATE_INIT;
  blendState.color = blend;
  blendState.alpha = blend;

  const WGPUTextureFormat idsFormat =
    this->RenderToImage ? ImageDepthFormat : window->GetPreferredSelectorIdsTextureFormat();

  WGPUColorTargetState targets[2];
  targets[0] = WGPU_COLOR_TARGET_STATE_INIT;
  targets[0].format = colorFormat;
  targets[0].blend = &blendState;
  targets[0].writeMask = WGPUColorWriteMask_All;

  // The ids the hardware selector reads. Integer formats cannot blend, and must not: an id is a
  // name, so the fragment nearest the eye has to replace what is there rather than mix with it.
  targets[1] = WGPU_COLOR_TARGET_STATE_INIT;
  targets[1].format = idsFormat;
  targets[1].blend = nullptr;
  targets[1].writeMask = WGPUColorWriteMask_All;

  WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
  fragment.module = shaderModule;
  fragment.entryPoint = WGPUStringView{ "fragmentMain", WGPU_STRLEN };
  fragment.targetCount = 2;
  fragment.targets = targets;

  const std::array<WGPUConstantEntry, 7> constants =
    RayCastConstants(slangSource, key.VolumeCount, key.BlendMode, key.PassFeatures,
      key.VolumeFeatures, key.ComponentLimit, key.PoolKind, key.WholeVolume);
  fragment.constantCount = constants.size();
  fragment.constants = constants.data();

  WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  layoutDescriptor.label = WGPUStringView{ "VolumeRayCastPipelineLayout", WGPU_STRLEN };
  // The fields of a volume's Slang types, when it selects any that have some, are a second group.
  const WGPUBindGroupLayout bindGroupLayouts[2] = { this->BindGroupLayout,
    this->SlangHookBindGroupLayout };
  layoutDescriptor.bindGroupLayoutCount = key.SlangHookLayout.empty() ? 1 : 2;
  layoutDescriptor.bindGroupLayouts = bindGroupLayouts;
  auto layout =
    vtkWebGPU::PipelineLayout::Acquire(wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));

  WGPURenderPipelineDescriptor descriptor = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "VolumeRayCastPipeline", WGPU_STRLEN };
  descriptor.layout = layout;
  descriptor.vertex.module = shaderModule;
  descriptor.vertex.entryPoint = WGPUStringView{ "vertexMain", WGPU_STRLEN };
  descriptor.vertex.bufferCount = 0;
  descriptor.fragment = &fragment;
  descriptor.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  // Keep the faces of the proxy box that point away from the camera so that a ray is cast once
  // per pixel even when the camera sits inside the box.
  descriptor.primitive.frontFace = WGPUFrontFace_CCW;
  descriptor.primitive.cullMode = WGPUCullMode_Back;
  descriptor.multisample.count = 1;
  descriptor.multisample.mask = 0xFFFFFFFF;

  auto pipeline =
    vtkWebGPU::RenderPipeline::Acquire(wgpuDeviceCreateRenderPipeline(device, &descriptor));
  if (slangSource)
  {
    const std::string rejection = PopValidationScope(window);
    if (!rejection.empty())
    {
      this->SlangRejectedPipelines[key] = rejection;
      return false;
    }
  }
  this->Pipeline = pipeline;
  this->Pipelines[key] = this->Pipeline;
  return true;
}

//------------------------------------------------------------------------------
bool vtkWebGPUVolumeRayCastCoordinator::vtkInternals::ReadImage(
  vtkWebGPURenderWindow* window, bool depth, int scalarType, vtkImageData* output)
{
  WGPUTexture texture = depth ? this->ImageDepth.Get() : this->ImageColor.Get();
  if (texture == nullptr || output == nullptr)
  {
    return false;
  }
  auto configuration = window->GetWGPUConfiguration();
  const std::uint32_t width = wgpuTextureGetWidth(texture);
  const std::uint32_t height = wgpuTextureGetHeight(texture);
  const std::uint32_t texelSize = 4;
  // A copy out of a texture has to start each row on a 256 byte boundary, so the rows are padded
  // on the way out and packed again below.
  const std::uint32_t bytesPerRow = ((width * texelSize + 255u) / 256u) * 256u;

  WGPUBufferDescriptor bufferDescriptor = WGPU_BUFFER_DESCRIPTOR_INIT;
  bufferDescriptor.label = WGPUStringView{ "VolumeRenderToImageReadback", WGPU_STRLEN };
  bufferDescriptor.size = static_cast<std::uint64_t>(bytesPerRow) * height;
  bufferDescriptor.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
  auto buffer = vtkWebGPU::Buffer::Acquire(configuration->CreateBuffer(bufferDescriptor));

  WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  from.texture = texture;
  WGPUTexelCopyBufferInfo to = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
  to.buffer = buffer;
  to.layout.bytesPerRow = bytesPerRow;
  to.layout.rowsPerImage = height;
  const WGPUExtent3D extent = { width, height, 1 };

  auto encoder = vtkWebGPU::CommandEncoder::Acquire(
    wgpuDeviceCreateCommandEncoder(configuration->GetDevice(), nullptr));
  wgpuCommandEncoderCopyTextureToBuffer(encoder, &from, &to, &extent);
  auto commands = vtkWebGPU::CommandBuffer::Acquire(wgpuCommandEncoderFinish(encoder, nullptr));
  auto queue = vtkWebGPU::Queue::Acquire(wgpuDeviceGetQueue(configuration->GetDevice()));
  WGPUCommandBuffer raw = commands;
  wgpuQueueSubmit(queue, 1, &raw);

  bool done = false;
  bool mapped = false;
  struct Waiting
  {
    bool* Done;
    bool* Mapped;
  } waiting{ &done, &mapped };
  WGPUBufferMapCallbackInfo callbackInfo = {};
  callbackInfo.mode = WGPUCallbackMode_AllowProcessEvents;
  callbackInfo.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* userdata, void*)
  {
    auto* state = static_cast<Waiting*>(userdata);
    *state->Mapped = status == WGPUMapAsyncStatus_Success;
    *state->Done = true;
  };
  callbackInfo.userdata1 = &waiting;
  wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, bufferDescriptor.size, callbackInfo);
  while (!done)
  {
    configuration->ProcessEvents();
  }
  if (!mapped)
  {
    return false;
  }

  const auto* bytes = static_cast<const std::uint8_t*>(
    wgpuBufferGetConstMappedRange(buffer, 0, bufferDescriptor.size));
  if (bytes == nullptr)
  {
    wgpuBufferUnmap(buffer);
    return false;
  }

  output->SetDimensions(static_cast<int>(width), static_cast<int>(height), 1);
  output->AllocateScalars(depth ? scalarType : VTK_UNSIGNED_CHAR, depth ? 1 : 4);
  const bool swap = this->PipelineColorFormat == WGPUTextureFormat_BGRA8Unorm ||
    this->PipelineColorFormat == WGPUTextureFormat_BGRA8UnormSrgb;
  for (std::uint32_t y = 0; y < height; ++y)
  {
    // A texture starts at its top row and a vtkImageData at its bottom one, so the rows are turned
    // over on the way across, as the render window does when it reads its own attachments back.
    const std::uint8_t* row = bytes + static_cast<std::size_t>(height - 1 - y) * bytesPerRow;
    for (std::uint32_t x = 0; x < width; ++x)
    {
      if (depth)
      {
        float value;
        std::memcpy(&value, row + x * texelSize, sizeof(value));
        switch (scalarType)
        {
          case VTK_UNSIGNED_CHAR:
            *static_cast<unsigned char*>(output->GetScalarPointer(x, y, 0)) =
              static_cast<unsigned char>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0));
            break;
          case VTK_UNSIGNED_SHORT:
            *static_cast<unsigned short*>(output->GetScalarPointer(x, y, 0)) =
              static_cast<unsigned short>(std::lround(std::clamp(value, 0.0f, 1.0f) * 65535.0));
            break;
          default:
            *static_cast<float*>(output->GetScalarPointer(x, y, 0)) = value;
            break;
        }
      }
      else
      {
        auto* out = static_cast<unsigned char*>(output->GetScalarPointer(x, y, 0));
        const std::uint8_t* in = row + x * texelSize;
        out[0] = swap ? in[2] : in[0];
        out[1] = in[1];
        out[2] = swap ? in[0] : in[2];
        out[3] = in[3];
      }
    }
  }
  wgpuBufferUnmap(buffer);
  return true;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::EnsureImageTargets(
  vtkWebGPURenderWindow* window)
{
  const int* size = window->GetSize();
  if (this->ImageColor != nullptr && this->ImageSize[0] == size[0] && this->ImageSize[1] == size[1])
  {
    return;
  }
  auto configuration = window->GetWGPUConfiguration();
  this->ImageSize[0] = size[0];
  this->ImageSize[1] = size[1];

  const auto make = [&](WGPUTextureFormat format, const char* label, vtkWebGPU::Texture& texture,
                      vtkWebGPU::TextureView& view)
  {
    WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ label, WGPU_STRLEN };
    descriptor.dimension = WGPUTextureDimension_2D;
    descriptor.size = { static_cast<std::uint32_t>(size[0]), static_cast<std::uint32_t>(size[1]),
      1 };
    descriptor.format = format;
    descriptor.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    descriptor.mipLevelCount = 1;
    descriptor.sampleCount = 1;
    texture = vtkWebGPU::Texture::Acquire(configuration->CreateTexture(descriptor));

    WGPUTextureViewDescriptor viewDescriptor = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    viewDescriptor.label = descriptor.label;
    viewDescriptor.format = format;
    viewDescriptor.dimension = WGPUTextureViewDimension_2D;
    viewDescriptor.mipLevelCount = 1;
    viewDescriptor.arrayLayerCount = 1;
    view = vtkWebGPU::TextureView::Acquire(configuration->CreateView(texture, viewDescriptor));
  };

  make(window->GetOffscreenColorTextureFormat(), "VolumeRenderToImageColor", this->ImageColor,
    this->ImageColorView);
  make(ImageDepthFormat, "VolumeRenderToImageDepth", this->ImageDepth, this->ImageDepthView);
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::UpdateLightVolume(
  vtkWebGPURenderWindow* window)
{
  if (this->LightVolumeSize == 0 || this->Pipeline == nullptr || this->BindGroup == nullptr ||
    this->LightBindGroup == nullptr)
  {
    return;
  }
  const bool slangSource = this->SlangRayCast != nullptr;
  const PipelineKey key = this->MakePipelineKey(window, this->SlangRayCast,
    this->SlangHookBindGroup != nullptr ? this->SlangHooks.LayoutSignature : std::string());

  // The rest of what the light volume is made from: the bricks that are there to cast a shadow,
  // and the program that follows the lights through them.
  std::vector<unsigned char> state = this->LightVolumeState;
  const auto note = [&state](const void* data, std::size_t bytes)
  {
    const auto* first = static_cast<const unsigned char*>(data);
    state.insert(state.end(), first, first + bytes);
  };
  const std::uint32_t constants[6] = { key.VolumeCount, key.PassFeatures, key.VolumeFeatures,
    key.ComponentLimit, key.PoolKind, key.WholeVolume ? 1u : 0u };
  const unsigned char filled = this->WholeFilled ? 1 : 0;
  note(&this->PageTableGeneration, sizeof(this->PageTableGeneration));
  note(&this->WholeTime, sizeof(this->WholeTime));
  note(&filled, sizeof(filled));
  note(constants, sizeof(constants));
  note(&key.SlangProgram, sizeof(key.SlangProgram));
  note(key.SlangHookLayout.data(), key.SlangHookLayout.size());
  // Selected types may make a shadow of anything they are handed, the camera and the values of
  // their own fields included, so theirs is cast again for every frame.
  const bool customized = slangSource && this->SlangRayCast->Selected;
  if (!customized && state == this->LightVolumeBuilt)
  {
    return;
  }

  // A light volume that nothing fills says that no light gets anywhere, so a frame whose light
  // pass cannot be recorded is drawn as one that does not scatter.
  const auto drawUnscattered = [this, window]()
  {
    const std::uint32_t flags = this->PassFlags & ~static_cast<std::uint32_t>(FlagScattering);
    window->GetWGPUConfiguration()->WriteBuffer(this->GlobalUniformBuffer,
      offsetof(GlobalUniforms, Flags), &flags, sizeof(flags), "VolumeGlobals");
    this->LightVolumeBuilt.clear();
  };

  // Told once for as long as it is the same thing that goes wrong, and again when it goes wrong
  // after a light pass that was run.
  const auto turnDown = [this](const std::string& rejection)
  {
    if (rejection != this->LightPassRejection)
    {
      vtkErrorWithObjectMacro(this->Self,
        << "The light pass of the Slang ray caster cannot be run, so the volumes are drawn "
           "without volumetric scattering:\n"
        << rejection);
      this->LightPassRejection = rejection;
    }
  };

  auto found = this->LightPipelines.find(key);
  if (found == this->LightPipelines.end())
  {
    WGPUDevice device = window->GetDevice();
    vtkWebGPU::ShaderModule lightModule;
    if (!slangSource)
    {
      const auto shaderModule =
        this->ShaderModules.find(std::pair<const void*, bool>(nullptr, this->RenderToImage));
      if (shaderModule == this->ShaderModules.end())
      {
        drawUnscattered();
        return;
      }
      lightModule = shaderModule->second;
    }
    else
    {
      // The light pass of a Slang program is a module of its own, made when it is first run.
      auto made = this->LightModules.find(this->SlangRayCast);
      if (made == this->LightModules.end())
      {
        std::string rejection = this->SlangRayCast->LightError;
        vtkWebGPU::ShaderModule shaderModule;
        if (!this->SlangRayCast->LightWGSL.empty())
        {
          WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
          wgsl.code = vtkWebGPUMakeStringView(this->SlangRayCast->LightWGSL);
          WGPUShaderModuleDescriptor moduleDescriptor = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
          moduleDescriptor.label = WGPUStringView{ "VolumeLightPass", WGPU_STRLEN };
          moduleDescriptor.nextInChain = &wgsl.chain;
          wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
          shaderModule = vtkWebGPU::ShaderModule::Acquire(
            wgpuDeviceCreateShaderModule(device, &moduleDescriptor));
          rejection = PopValidationScope(window);
          if (!rejection.empty())
          {
            shaderModule = nullptr;
          }
        }
        if (shaderModule == nullptr)
        {
          // Kept with the program, which is what it is told of for as long as it is selected.
          this->SlangRayCast->LightError = rejection;
        }
        made = this->LightModules.emplace(this->SlangRayCast, shaderModule).first;
      }
      lightModule = made->second;
      if (lightModule == nullptr)
      {
        this->LightPipelines.emplace(key, nullptr);
        turnDown(this->SlangRayCast->LightError);
        drawUnscattered();
        return;
      }
    }
    const std::array<WGPUConstantEntry, 7> pipelineConstants =
      RayCastConstants(slangSource, key.VolumeCount, key.BlendMode, key.PassFeatures,
        key.VolumeFeatures, key.ComponentLimit, key.PoolKind, key.WholeVolume);

    WGPUPipelineLayoutDescriptor layoutDescriptor = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layoutDescriptor.label = WGPUStringView{ "VolumeLightPipelineLayout", WGPU_STRLEN };
    const WGPUBindGroupLayout bindGroupLayouts[2] = { this->BindGroupLayout,
      this->SlangHookBindGroupLayout };
    layoutDescriptor.bindGroupLayoutCount = key.SlangHookLayout.empty() ? 1 : 2;
    layoutDescriptor.bindGroupLayouts = bindGroupLayouts;
    auto layout =
      vtkWebGPU::PipelineLayout::Acquire(wgpuDeviceCreatePipelineLayout(device, &layoutDescriptor));

    WGPUComputePipelineDescriptor descriptor = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
    descriptor.label = WGPUStringView{ "VolumeLightPipeline", WGPU_STRLEN };
    descriptor.layout = layout;
    descriptor.compute.module = lightModule;
    descriptor.compute.entryPoint = WGPUStringView{ "lightMain", WGPU_STRLEN };
    descriptor.compute.constantCount = pipelineConstants.size();
    descriptor.compute.constants = pipelineConstants.data();
    // As for the pipeline of the march, one built from Slang may be turned down.
    if (slangSource)
    {
      wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
    }
    auto pipeline =
      vtkWebGPU::ComputePipeline::Acquire(wgpuDeviceCreateComputePipeline(device, &descriptor));
    if (slangSource)
    {
      const std::string rejection = PopValidationScope(window);
      if (!rejection.empty())
      {
        pipeline = nullptr;
        this->SlangRayCast->LightError = rejection;
      }
    }
    found = this->LightPipelines.emplace(key, pipeline).first;
  }
  if (found->second == nullptr)
  {
    if (slangSource)
    {
      turnDown(this->SlangRayCast->LightError);
    }
    drawUnscattered();
    return;
  }

  // Recorded with the frame, ahead of the pass that reads the light volume.
  WGPUCommandEncoder encoder = window->GetCommandEncoder();
  if (encoder == nullptr)
  {
    vtkLogF(ERROR, "The lights cannot be followed through a volume outside of a frame.");
    drawUnscattered();
    return;
  }
  // A column of a slab to an invocation, eight by eight of them to a group.
  const std::uint32_t groups = (this->LightVolumeSize + 7) / 8;
  auto pass =
    vtkWebGPU::ComputePassEncoder::Acquire(wgpuCommandEncoderBeginComputePass(encoder, nullptr));
  wgpuComputePassEncoderSetPipeline(pass, found->second);
  wgpuComputePassEncoderSetBindGroup(pass, 0, this->LightBindGroup, 0, nullptr);
  if (slangSource && this->SlangHookBindGroup != nullptr)
  {
    wgpuComputePassEncoderSetBindGroup(pass, 1, this->SlangHookBindGroup, 0, nullptr);
  }
  wgpuComputePassEncoderDispatchWorkgroups(pass, groups, groups, this->LightVolumeSlabs);
  wgpuComputePassEncoderEnd(pass);
  this->LightVolumeBuilt = std::move(state);
  this->LightPassRejection.clear();
  ++this->LightPasses;
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::RecordRenderPass(
  vtkWebGPURenderWindow* window)
{
  if (this->Pipeline == nullptr || this->BindGroup == nullptr)
  {
    return;
  }

  if (this->RenderToImage)
  {
    this->EnsureImageTargets(window);
  }

  WGPURenderPassColorAttachment attachments[2];
  attachments[0] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  attachments[1] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  if (this->RenderToImage)
  {
    // Cleared, and aimed away from the window: the mode is documented to ignore the rest of the
    // scene and to leave a transparent background outside the volume.
    attachments[0].view = this->ImageColorView;
    attachments[0].loadOp = WGPULoadOp_Clear;
    attachments[0].clearValue = { 0.0, 0.0, 0.0, 0.0 };
    attachments[1].view = this->ImageDepthView;
    attachments[1].loadOp = WGPULoadOp_Clear;
    attachments[1].clearValue = { 1.0, 1.0, 1.0, 1.0 };
  }
  else
  {
    attachments[0].view = window->GetOffscreenColorAttachmentView();
    attachments[0].loadOp = WGPULoadOp_Load;
    // Loaded, not cleared: the geometry drawn before this pass has already named itself here, and
    // the volume only replaces those ids where it is solid enough to hide what is behind it.
    attachments[1].view = window->GetHardwareSelectorAttachmentView();
    attachments[1].loadOp = WGPULoadOp_Load;
  }
  attachments[0].storeOp = WGPUStoreOp_Store;
  attachments[1].storeOp = WGPUStoreOp_Store;

  WGPURenderPassDescriptor descriptor = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  descriptor.label = WGPUStringView{ "vtkWebGPUVolumeRayCastCoordinator", WGPU_STRLEN };
  descriptor.colorAttachmentCount = 2;
  descriptor.colorAttachments = attachments;
  descriptor.depthStencilAttachment = nullptr;

  auto pass = vtkWebGPU::RenderPassEncoder::Acquire(window->NewRenderPass(descriptor));
  if (pass == nullptr)
  {
    return;
  }

  wgpuRenderPassEncoderSetViewport(pass, this->ViewportRectangle[0], this->ViewportRectangle[1],
    this->ViewportRectangle[2], this->ViewportRectangle[3], 0.0f, 1.0f);
  wgpuRenderPassEncoderSetScissorRect(pass, static_cast<std::uint32_t>(this->ViewportRectangle[0]),
    static_cast<std::uint32_t>(this->ViewportRectangle[1]),
    static_cast<std::uint32_t>(this->ViewportRectangle[2]),
    static_cast<std::uint32_t>(this->ViewportRectangle[3]));
  wgpuRenderPassEncoderSetPipeline(pass, this->Pipeline);
  wgpuRenderPassEncoderSetBindGroup(pass, 0, this->BindGroup, 0, nullptr);
  if (this->SlangRayCast != nullptr && this->SlangHookBindGroup != nullptr)
  {
    wgpuRenderPassEncoderSetBindGroup(pass, 1, this->SlangHookBindGroup, 0, nullptr);
  }
  wgpuRenderPassEncoderDraw(pass, this->DrawFullScreen ? 6 : 36, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
}

//------------------------------------------------------------------------------
void vtkWebGPUVolumeRayCastCoordinator::vtkInternals::Render(
  vtkWebGPURenderWindow* window, vtkRenderer* renderer)
{
  if (this->Rendered || this->Contributions.empty())
  {
    return;
  }
  this->Rendered = true;
  this->LastWindow = window;

  // A renderer can be moved to another render window, and nothing built on the old device may be
  // touched by the new one.
  WGPUDevice device = window->GetDevice();
  if (this->DeviceIdentity != nullptr && this->DeviceIdentity != device)
  {
    this->ReleaseDeviceResources();
  }
  this->DeviceIdentity = device;
  WGPULimits limits = WGPU_LIMITS_INIT;
  if (wgpuDeviceGetLimits(device, &limits) == WGPUStatus_Success)
  {
    this->StorageBindingLimit = limits.maxStorageBufferBindingSize;
  }

  this->EnsurePlaceholders(window);
  // The pool has to exist before the uniforms, which tell the shader its geometry, and the
  // uniforms have to be worked out before residency, which needs to know where the bricks are.
  const int brickSize = this->Self->GetPoolBrickSize();
  std::size_t bricks = 0;
  // Size the pool for the widest format the pass will actually put in it.
  std::uint32_t bytesPerVoxel = 1;
  for (const auto& contribution : this->Contributions)
  {
    std::size_t count = 1;
    for (int axis = 0; axis < 3; ++axis)
    {
      count *= std::max(1, (contribution.Dimensions[axis] - 1) / brickSize + 1);
    }
    bricks += count;
    const std::uint32_t channels = static_cast<std::uint32_t>(contribution.PoolChannels);
    bytesPerVoxel = std::max(bytesPerVoxel,
      channels *
        (contribution.BytePool       ? 1u
            : contribution.ShortPool ? 2u
                                     : 4u));
  }
  const bool whole = this->WantsWholeVolume();
  if (whole != this->WholeVolume)
  {
    // Whichever way it was kept is not the way it is going to be read.
    this->WholeVolume = whole;
    this->ReleaseWholeVolume();
    if (whole)
    {
      // Nothing is left for the pool to hold, and what it grew to is not kept beside the volume.
      this->Pool.ReleaseGraphicsResources();
      this->BrickContent.clear();
    }
    for (const auto& contribution : this->Contributions)
    {
      this->Pool.Forget(contribution.BrickSource);
    }
    this->BrickRanges.clear();
    this->BrickOpacity.clear();
  }
  else if (!whole && this->WholeTexture != nullptr)
  {
    this->ReleaseWholeVolume();
  }
  // A volume kept whole asks nothing of the pool, which then stays as small as it can be.
  this->Pool.Configure(window, brickSize,
    static_cast<std::size_t>(this->Self->GetBrickPoolSizeMB()) << 20, whole ? 1 : bricks,
    bytesPerVoxel);
  this->Pool.BeginFrame();
  this->UpdateTransferFunctions(window);
  this->UpdateDepthView(window);
  this->UpdateUniforms(window, renderer);
  this->UpdateCells(window);
  this->UpdateResidency(window, renderer);
  this->UpdateBindGroup(window);
  this->UpdateSlangRayCast(window, renderer);
  // Twice at most: the selected types fall back to the default ones, and those to the WGSL.
  for (int attempt = 0; !this->EnsurePipeline(window) && attempt < 2; ++attempt)
  {
    this->UpdateSlangRayCast(window, renderer);
  }
  this->UpdateLightVolume(window);
  this->RecordRenderPass(window);
}

VTK_ABI_NAMESPACE_END
