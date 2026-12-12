// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkWebGPUShadowMaps
 * @brief Draws and binds the shadow maps of a WebGPU renderer.
 *
 * A light that casts shadows gets one layer of a depth texture array. The layer holds the depth of
 * the occluders seen from the light, in a view fitted to the bounds of all the occluders. That
 * view does not depend on the camera of the renderer, so the maps are only drawn again when a
 * light or a prop is modified.
 *
 * The occluders are drawn with the pipelines of their mappers, into attachments that have the
 * formats of the attachments of the renderer. The scene bind group always has the three bindings
 * of the shadow maps, which hold placeholders while the renderer draws no shadows, so that the
 * pipelines of the props do not depend on whether shadows are drawn.
 */

#ifndef vtkWebGPUShadowMaps_h
#define vtkWebGPUShadowMaps_h

#include "Private/vtkWebGPUHandle.h" // for vtkWebGPU::Handle
#include "vtkSmartPointer.h"         // for vtkSmartPointer
#include "vtkTimeStamp.h"            // for vtkTimeStamp

#include <cstdint> // for std::uint32_t
#include <vector>  // for std::vector

VTK_ABI_NAMESPACE_BEGIN
class vtkLight;
class vtkProp;
class vtkWebGPUCamera;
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
  static constexpr std::uint32_t MapsBinding = 12;
  static constexpr std::uint32_t SamplerBinding = 13;
  ///@}

  /**
   * Whether a light casts shadows. vtkLight::CAST_SHADOWS() decides when the light has it.
   * Otherwise, every light casts shadows but a headlight. Positional lights only cast shadows
   * when their cone angle is below 90 degrees.
   */
  static bool LightCastsShadows(vtkLight* light);

  /**
   * Whether a prop is drawn in the shadow maps. Only a visible vtkProp3D other than a skybox can
   * be. vtkProp::SHADOW_OCCLUDER() decides when the prop has it. Otherwise, a prop is an occluder
   * when it has opaque geometry.
   */
  static bool IsOccluder(vtkProp* prop);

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
   * Add the entries of the scene bind group. While the maps are drawn, they cannot be bound, and
   * the placeholder takes their place.
   */
  void AddBindGroupEntries(std::vector<WGPUBindGroupEntry>& entries, bool drawingMaps) const;

  void ReleaseGraphicsResources();

private:
  struct ShadowLight
  {
    vtkLight* Light = nullptr;
    // Layer of the depth texture array, or -1 when the light casts no shadow.
    int Layer = -1;
  };

  bool NeedsDrawing(vtkWebGPURenderer* renderer) const;
  void FitLightCameras(vtkWebGPURenderer* renderer);
  void DrawMaps(vtkWebGPURenderer* renderer);
  void WriteParameters(vtkWebGPURenderer* renderer);

  bool Active = false;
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
  // When the maps were last drawn, and whether they have to be drawn whatever the time stamps.
  vtkTimeStamp DrawTime;
  bool Outdated = true;

  vtkWebGPU::Texture Maps;
  vtkWebGPU::TextureView MapsView;
  std::vector<vtkWebGPU::TextureView> LayerViews;
  vtkWebGPU::Texture Placeholder;
  vtkWebGPU::TextureView PlaceholderView;
  vtkWebGPU::Sampler Sampler;
  vtkWebGPU::Buffer Parameters;
  std::size_t ParametersCapacity = 0;
  // The color and selector attachments that the pipelines of the props write while the depth of
  // a map is drawn. Nothing reads them.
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
