// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkWebGPUShadowMaps
 * @brief Draws and binds the shadow maps of a WebGPU renderer.
 *
 * A light that casts shadows gets one layer of a depth texture array. The layer holds the depth of
 * the occluders seen from the light, in a view fitted to the bounds of all the occluders. That
 * view does not depend on the camera of the renderer, so the maps are only drawn again when a
 * light moves or a prop is modified.
 *
 * While translucent props cast shadows, the light also gets a layer of two more arrays: the depth
 * of the nearest translucent occluder, and the light that the translucent occluders in front of the
 * opaque ones let through, which each of their fragments multiplies. A position behind the nearest
 * translucent occluder receives that light.
 *
 * The polydata mappers of VTK, not their subclasses, which can add shader code of their own, draw
 * the occluders with pipelines that have no color targets, in a render pass that has the map
 * alone, and fragment shaders that keep only what discards or moves a fragment, or none. The
 * other occluders, which other mappers draw, are drawn after them with the
 * pipelines of their mappers, into color and selector attachments that have the formats of those of
 * the renderer. The scene bind group layout has the six bindings of the shadow maps while the
 * renderer draws shadows, and placeholders take the place of the maps while they are drawn, and of
 * the maps of the translucent props while none cast shadows.
 */

#ifndef vtkWebGPUShadowMaps_h
#define vtkWebGPUShadowMaps_h

#include "Private/vtkWebGPUHandle.h" // for vtkWebGPU::Handle
#include "vtkSmartPointer.h"         // for vtkSmartPointer
#include "vtkTimeStamp.h"            // for vtkTimeStamp

#include <array>         // for std::array
#include <cstdint>       // for std::uint32_t
#include <unordered_set> // for std::unordered_set
#include <vector>        // for std::vector

VTK_ABI_NAMESPACE_BEGIN
class vtkLight;
class vtkObject;
class vtkProp;
class vtkWebGPUCamera;
class vtkWebGPUComputePass;
class vtkWebGPUConfiguration;
class vtkWebGPURenderer;

class vtkWebGPUShadowMaps
{
public:
  vtkWebGPUShadowMaps();
  ~vtkWebGPUShadowMaps();

  ///@{
  /**
   * Bindings of the shadow maps in the scene bind group: the parameters of the shadow of each
   * light, the depth texture array and its comparison sampler.
   */
  static constexpr std::uint32_t ParametersBinding = 11;
  ///@}

  /**
   * The parameters of the shadows are in a uniform buffer, which counts against no limit of
   * storage buffers, so it holds a fixed number of lights: lights after these cast no shadows.
   * The WGSL and Slang shaders declare the same number.
   */
  static constexpr std::size_t MaximumNumberOfLights = 64;

  ///@{
  static constexpr std::uint32_t MapsBinding = 12;
  static constexpr std::uint32_t SamplerBinding = 13;
  ///@}

  ///@{
  /**
   * Bindings of the maps of the translucent props: the depth of the nearest one, compared with the
   * sampler of the shadow maps, and the light that they let through, with a filtering sampler.
   */
  static constexpr std::uint32_t TranslucentMapsBinding = 14;
  static constexpr std::uint32_t TransmittanceBinding = 15;
  static constexpr std::uint32_t TransmittanceSamplerBinding = 16;
  ///@}

  /**
   * Whether a light casts shadows. vtkLight::CAST_SHADOWS() decides when the light has it.
   * Otherwise, every light casts shadows but a headlight. Positional lights only cast shadows
   * when their cone angle is below 90 degrees.
   */
  static bool LightCastsShadows(vtkLight* light);

  /**
   * Whether a prop is drawn in the opaque shadow maps: a visible vtkProp3D with bounds and opaque
   * geometry that it draws with depth. A skybox, a volume, an actor without a mapper or with a
   * compute point cloud mapper, and a prop other than an actor with translucent geometry, such as a
   * translucent image, are not, nor is an actor of another mapper than the polydata mappers with
   * translucent geometry while the renderer uses its deep framebuffer, which draws it without
   * depth. The polydata mappers draw the opaque blocks of a composite dataset in the opaque maps,
   * and IsTranslucentOccluder() tells whether translucent geometry casts shadows through the maps
   * of the translucent props. A vtkProp::SHADOW_OCCLUDER() of 0 leaves the prop out; a key of 1
   * changes nothing. An actor of opacity 0 that nothing can give another opacity is left out too,
   * as in IsTranslucentOccluder(). An assembly is an occluder when one of its parts is, with the
   * keys of the assembly, which it gives its parts as it draws them.
   */
  static bool IsOccluder(vtkWebGPURenderer* renderer, vtkProp* prop);

  /**
   * Whether a prop casts a shadow through the maps of the translucent props: a visible actor with
   * translucent geometry that a polydata mapper of VTK draws, unless vtkProp::SHADOW_OCCLUDER() is
   * 0 or nothing can give it an opacity above 0: its opacity is 0, and it has neither a back face
   * property, nor block opacities in its composite or glyph mapper, nor shader code of its own,
   * nor a Slang program. It lets 1 - opacity of the light through, tinted by its color in
   * proportion to its opacity, to what is behind it. An assembly is one when one of its parts is,
   * with the keys of the assembly.
   */
  static bool IsTranslucentOccluder(vtkProp* prop);

  /**
   * Whether a prop that is not an assembly is drawn into the maps with the pipelines that the
   * polydata mappers build for them, which have no color targets: an actor whose mapper is exactly
   * vtkWebGPUPolyDataMapper, vtkCompositePolyDataMapper or vtkWebGPUGlyph3DMapper, or an image
   * slice whose mapper is exactly vtkWebGPUImageSliceMapper. Another prop, such as one whose
   * mapper is a subclass of these, is drawn with the pipelines of its frame, and its mapper builds
   * none for the maps.
   */
  static bool DrawsDepthOnly(vtkProp* prop);

  /**
   * Format of the light that the translucent props let through.
   */
  static constexpr WGPUTextureFormat TransmittanceFormat = WGPUTextureFormat_RGBA8Unorm;

  /**
   * Whether a prop receives shadows. vtkProp::SHADOW_RECEIVER() decides when the prop has it.
   */
  static bool IsReceiver(vtkProp* prop);

  /**
   * Find out whether the renderer draws shadows in this frame: it does when it uses shadows and
   * has a light that casts them and an occluder. Called before the props synchronize their device
   * resources, whose shaders depend on it.
   */
  bool Configure(vtkWebGPURenderer* renderer);
  bool IsActive() const { return this->Active; }

  /**
   * Create the resources that the scene bind group binds, for the lights the renderer uploads.
   * Returns true when one of them was replaced, so that the bind group has to be created again.
   */
  bool Allocate(vtkWebGPURenderer* renderer);

  /**
   * Draw the shadow maps when they are outdated, and upload the parameters of the shadows, which
   * depend on the camera of the renderer.
   */
  void Update(vtkWebGPURenderer* renderer);

  static void AddLayoutEntries(std::vector<WGPUBindGroupLayoutEntry>& entries);

  /**
   * Add the entries of the scene bind group, when its layout has the shadow entries. While the maps
   * are drawn, they cannot be bound, and the placeholder takes their place.
   */
  void AddBindGroupEntries(std::vector<WGPUBindGroupEntry>& entries, bool drawingMaps) const;

  void ReleaseGraphicsResources();

private:
  struct ShadowLight
  {
    vtkLight* Light = nullptr;
    // Layer of the depth texture array, or -1 when the light casts no shadow.
    int Layer = -1;
    // The position and the direction of the light that its map was drawn with, in world
    // coordinates.
    std::array<double, 3> Position = {};
    std::array<double, 3> Direction = {};
    // The half angle of the cone of a spot light, in degrees.
    double ConeAngle = 0.0;
    // Whether the map was drawn with a perspective projection, as for a spot light.
    bool Perspective = false;
  };

  // What places a part of an assembly that casts shadows, and what the part draws with, as the maps
  // were drawn. An assembly modifies its parts whenever it places them, to draw them or to compute
  // its bounds, so their time stamps cannot tell whether they changed.
  struct PartState
  {
    vtkProp* Part = nullptr;
    bool Translucent = false;
    std::array<double, 16> Matrix = {};
    // The mapper, the property, the back face property, the texture and the shader property.
    std::array<vtkObject*, 5> Objects = {};
    // ForceOpaque and ForceTranslucent.
    std::array<bool, 2> Forced = {};
    bool operator==(const PartState& other) const;
    bool operator!=(const PartState& other) const { return !(*this == other); }
  };
  std::vector<PartState> GetPartStates(vtkWebGPURenderer* renderer) const;

  // Whether one of the compute passes can write the buffers of what a prop that casts shadows
  // draws: its polydata mapper, or that of a part of an assembly that casts shadows, shares them
  // with the pass through compute render buffers.
  // The passes of the compute pipelines of the renderer that run before or after it draws, set up
  // or not.
  static std::unordered_set<vtkWebGPUComputePass*> GetComputePasses(
    vtkWebGPURenderer* renderer, bool preRender, bool postRender);
  static bool SharesBuffersWithCompute(const std::unordered_set<vtkWebGPUComputePass*>& passes,
    vtkWebGPURenderer* renderer, vtkProp* prop, bool translucent);

  bool NeedsDrawing(vtkWebGPURenderer* renderer) const;
  void FitLightCameras(vtkWebGPURenderer* renderer);
  void DrawMaps(vtkWebGPURenderer* renderer);
  void DrawTranslucentMaps(
    vtkWebGPURenderer* renderer, WGPUBindGroup sceneBindGroup, std::size_t layer);
  void AllocateAttachments(vtkWebGPURenderer* renderer);
  void ReleaseTranslucentMaps();
  void WriteParameters(vtkWebGPURenderer* renderer);

  bool Active = false;
  // Whether a translucent prop casts shadows in this frame.
  bool HasTranslucentOccluders = false;
  std::uint32_t Resolution = 0;
  std::uint32_t Layers = 0;
  WGPUTextureFormat ColorFormat = WGPUTextureFormat_Undefined;
  WGPUTextureFormat IdsFormat = WGPUTextureFormat_Undefined;
  WGPUTextureFormat DepthFormat = WGPUTextureFormat_Undefined;

  // One entry per light of the renderer's light buffer, in the same order.
  std::vector<ShadowLight> Lights;
  // One camera per layer, with the view of its light.
  std::vector<vtkSmartPointer<vtkWebGPUCamera>> LightCameras;
  std::vector<vtkProp*> Occluders;
  std::vector<vtkProp*> TranslucentOccluders;
  std::vector<PartState> PartStates;
  // When the maps were last drawn, and whether they have to be drawn whatever the time stamps.
  vtkTimeStamp DrawTime;
  bool Outdated = true;
  // Whether a compute pass that runs after the renderer draws could write the buffers of an
  // occluder when the maps were last drawn: it moves the occluder after them, and the next frame
  // draws them again, even once the pass is released.
  bool PostRenderComputeWrites = false;

  vtkWebGPU::Texture Maps;
  vtkWebGPU::TextureView MapsView;
  std::vector<vtkWebGPU::TextureView> LayerViews;
  vtkWebGPU::Texture Placeholder;
  vtkWebGPU::TextureView PlaceholderView;
  vtkWebGPU::Sampler Sampler;
  // The maps of the translucent occluders: the depth of the nearest one, and the light that they
  // let through, while some cast shadows.
  std::uint32_t TranslucentLayers = 0;
  vtkWebGPU::Texture TranslucentMaps;
  vtkWebGPU::TextureView TranslucentMapsView;
  std::vector<vtkWebGPU::TextureView> TranslucentLayerViews;
  vtkWebGPU::Texture Transmittance;
  vtkWebGPU::TextureView TransmittanceView;
  std::vector<vtkWebGPU::TextureView> TransmittanceLayerViews;
  vtkWebGPU::Texture TransmittancePlaceholder;
  vtkWebGPU::TextureView TransmittancePlaceholderView;
  vtkWebGPU::Sampler TransmittanceSampler;
  vtkWebGPU::Buffer Parameters;
  // The color and selector attachments of the render pass that draws the occluders of the other
  // mappers into a map, only allocated while there are some. Nothing reads them.
  std::uint32_t AttachmentsResolution = 0;
  vtkWebGPU::Texture Color;
  vtkWebGPU::TextureView ColorView;
  vtkWebGPU::Texture Ids;
  vtkWebGPU::TextureView IdsView;
  // One buffer of scene transforms per layer.
  std::vector<vtkWebGPU::Buffer> LightTransforms;
};

VTK_ABI_NAMESPACE_END
#endif
// VTK-HeaderTest-Exclude: vtkWebGPUShadowMaps.h
