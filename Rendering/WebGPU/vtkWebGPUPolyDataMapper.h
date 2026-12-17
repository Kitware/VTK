// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#ifndef vtkWebGPUPolyDataMapper_h
#define vtkWebGPUPolyDataMapper_h

#include "vtkPolyDataMapper.h"

#include "vtkProperty.h"                       // for VTK_SURFACE constants
#include "vtkRenderingWebGPUModule.h"          // for export macro
#include "vtkWeakPointer.h"                    // for ivar
#include "vtkWebGPUCellToPrimitiveConverter.h" // for TopologySourceType
#include "vtkWebGPUComputePipeline.h"          // for ivar
#include "vtkWebGPUShaderProperty.h"           // for the Slang shader property ivar
#include "vtkWrappingHints.h"                  // For VTK_MARSHALAUTO
#include "vtk_wgpu.h"                          // for webgpu C API

#include <array>         // for ivar
#include <memory>        // for ivar
#include <unordered_set> // for the not set compute render buffers
#include <utility>       // for std::pair
#include <vector>        // for ivar

VTK_ABI_NAMESPACE_BEGIN
class vtkCellArray;
class vtkOverrideAttribute;
class vtkWebGPUActor;
class vtkWebGPUBoundaryEdges;
class vtkWebGPURenderWindow;
class vtkWebGPURenderer;
class vtkWebGPUComputeRenderBuffer;
class vtkWebGPUTexture;
class vtkWebGPUConfiguration;

class VTKRENDERINGWEBGPU_EXPORT VTK_MARSHALAUTO vtkWebGPUPolyDataMapper : public vtkPolyDataMapper
{
public:
  static vtkWebGPUPolyDataMapper* New();
  VTK_NEWINSTANCE
  static vtkOverrideAttribute* CreateOverrideAttributes();
  vtkTypeMacro(vtkWebGPUPolyDataMapper, vtkPolyDataMapper);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * All the attributes supported by the point data buffer
   */
  enum PointDataAttributes : int
  {
    POINT_POSITIONS = 0,
    POINT_COLORS,
    POINT_NORMALS,
    POINT_TANGENTS,
    POINT_UVS,
    POINT_COLOR_UVS,
    POINT_NB_ATTRIBUTES,
    POINT_UNDEFINED
  };

  /**
   * All the attributes supported by the cell data buffer
   */
  enum CellDataAttributes : int
  {
    CELL_COLORS = 0,
    CELL_NORMALS,
    CELL_NB_ATTRIBUTES,
    CELL_UNDEFINED
  };

  /**
   * This mapper uses different `WGPURenderPipeline` to render
   * a list of primitives. Each pipeline uses an appropriate
   * shader module, bindgroup and primitive type.
   */
  enum GraphicsPipelineType : int
  {
    // Pipeline that renders points, is best suitable for rendering 1-pixel wide points.
    GFX_PIPELINE_POINTS = 0,
    GFX_PIPELINE_POINTS_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that renders points using a square or circle shape.
    GFX_PIPELINE_POINTS_SHAPED,
    GFX_PIPELINE_POINTS_SHAPED_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that is best suitable for rendering 1-pixel thick line segments
    GFX_PIPELINE_LINES,
    GFX_PIPELINE_LINES_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that can render lines thicker than 1-pixel. This pipeline does not
    // create joining geometry between contiguous line segments in a polyline.
    GFX_PIPELINE_LINES_THICK,
    GFX_PIPELINE_LINES_THICK_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that renders lines with rounded caps and rounded joins.
    GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN,
    GFX_PIPELINE_LINES_ROUND_CAP_ROUND_JOIN_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that renders lines with miter joins.
    GFX_PIPELINE_LINES_MITER_JOIN,
    GFX_PIPELINE_LINES_MITER_JOIN_HOMOGENEOUS_CELL_SIZE,
    // Pipeline that renders triangles
    GFX_PIPELINE_TRIANGLES,
    GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE,
    GFX_PIPELINE_NB_TYPES
  };

  vtkPolyDataMapper::MapperHashType GenerateHash(vtkPolyData* polydata) override;

  /**
   * Implemented by sub classes. Actual rendering is done here.
   */
  void RenderPiece(vtkRenderer* renderer, vtkActor* act) override;

  /**
   * Release any graphics resources that are being consumed by this mapper.
   * The parameter window could be used to determine which graphic
   * resources to release.
   */
  void ReleaseGraphicsResources(vtkWindow*) override;

  /**
   * @warning: INTERNAL METHOD - NOT INTENDED FOR GENERAL USE
   * DO NOT USE THIS METHOD OUTSIDE OF THE RENDERING PROCESS
   * Used by vtkHardwareSelector to determine if the prop supports hardware
   * selection.
   */
  bool GetSupportsSelection() override { return false; }

  /**
   * Select a data array from the point/cell data
   * and map it to a generic vertex attribute.
   * vertexAttributeName is the name of the vertex attribute.
   * dataArrayName is the name of the data array.
   * fieldAssociation indicates when the data array is a point data array or
   * cell data array (vtkDataObject::FIELD_ASSOCIATION_POINTS or
   * (vtkDataObject::FIELD_ASSOCIATION_CELLS).
   * componentno indicates which component from the data array must be passed as
   * the attribute. If -1, then all components are passed.
   */
  void MapDataArrayToVertexAttribute(const char* vertexAttributeName, const char* dataArrayName,
    int fieldAssociation, int componentno = -1) override;

  /**
   * This method will Map the specified data array for use as
   * a texture coordinate for texture tname. The actual
   * attribute will be named tname_coord so as to not
   * conflict with the texture sampler definition which will
   * be tname.
   */
  void MapDataArrayToMultiTextureAttribute(const char* tname, const char* dataArrayName,
    int fieldAssociation, int componentno = -1) override;

  /**
   * Remove a vertex attribute mapping.
   */
  void RemoveVertexAttributeMapping(const char* vertexAttributeName) override;

  /**
   * Remove all vertex attributes.
   */
  void RemoveAllVertexAttributeMappings() override;

  /**
   * Choose how point coordinates are shifted before they are converted to 32-bit floats. The
   * WebGPU mapper only shifts, it does not scale:
   * - DISABLE_SHIFT_SCALE and MANUAL_SHIFT_SCALE never shift.
   * - AUTO_SHIFT_SCALE (the default) shifts by the center of the points' bounds, when they are far
   *   from the origin relative to their size.
   * - ALWAYS_AUTO_SHIFT_SCALE and AUTO_SHIFT always shift by the center of the points' bounds.
   * - FOCAL_POINT_SHIFT_SCALE and NEAR_PLANE_SHIFT_SCALE shift by the point that the camera
   *   suggests, see vtkCamera::GetFocalPointShift() and vtkCamera::GetNearPlaneShift().
   *
   * The shift keeps the points' distances from each other. The view matrix is still converted to
   * 32-bit floats on its own, so when the camera is far from the world's origin, it moves in steps
   * of the precision that a float has there.
   */
  void SetVBOShiftScaleMethod(int method) override;

  /**
   * allows a mapper to update a selections color buffers
   * Called from a prop which in turn is called from the selector
   */
  void ProcessSelectorPixelBuffers(
    vtkHardwareSelector* sel, std::vector<unsigned int>& pixeloffsets, vtkProp* prop) override;

  /**
   * Returns an already configured (ready to be added to a vtkWebGPUComputePipeline) buffer bound to
   * the given group and binding.
   *
   * All point data (positions, normals, colors, ...) of this mapper is contained within the single
   * returned buffer. To access the requested (specified by 'attribute') part of the buffer, an
   * offset and a length are automatically bound as uniforms on the 'uniformsGroups' and
   * 'uniformsBinding' given.
   * The offset can then be used in the shader to access the relevant part of the buffer while the
   * length can be used for bounds checking
   *
   * @warning: The returned buffer is already configured and should immediately be inserted into a
   * compute pipeline via vtkWebGPUComputePipeline::AddBuffer() without further modifications
   * through vtkWebGPUComputeBuffer setter methods (other than SetLabel())
   */
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> AcquirePointAttributeComputeRenderBuffer(
    PointDataAttributes attribute, int bufferGroup, int bufferBinding, int uniformsGroup,
    int uniformsBinding);

  /**
   * Same as AcquirePointAttributeComputeRenderBuffer but for cell data attributes
   */
  vtkSmartPointer<vtkWebGPUComputeRenderBuffer> AcquireCellAttributeComputeRenderBuffer(
    CellDataAttributes attribute, int bufferGroup, int bufferBinding, int uniformsGroup,
    int uniformsBinding);

  static const char* GetSlangShaderSource();

  ///@{
  /**
   * The mapper's own Slang customization (module, specializations, buffers, uniforms),
   * used instead of the actor's shader property when set: how the data is drawn is the
   * mapper's decision. None by default.
   */
  void SetSlangShaderProperty(vtkWebGPUShaderProperty* property);
  vtkGetSmartPointerMacro(SlangShaderProperty, vtkWebGPUShaderProperty);
  ///@}

  /**
   * Called by the actor before it binds its Slang resources each frame: brings the input
   * up to date and fires vtkCommand::UpdateShaderEvent, so that an observer (Python's
   * vtkmodules.util.vtkMapper.VTKPythonMapperBase, say) sets up the mapper's Slang
   * customization from the input. Without an observer (a browser's renderer) the mapper
   * draws the state it has.
   */
  virtual void PrepareSlang(vtkRenderer* renderer, vtkActor* actor);

  ///@{
  /**
   * The renderer and actor PrepareSlang prepares, while it fires UpdateShaderEvent, for
   * the observer to read; nullptr otherwise.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkRenderer* GetCurrentRenderer() { return this->CurrentRenderer; }
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  vtkActor* GetCurrentActor() { return this->CurrentActor; }
  ///@}

  ///@{
  /**
   * Draw the input's polygons this many times (default 1), as instances: one draw of
   * the triangles with this instance count. Slang hooks see the instance as
   * `VertexContext.instanceId` and `FragmentContext.instanceId` (0 to the count less one)
   * and place each instance's points themselves (the vertex hook), so the input is a
   * template: a mesh drawn once per instance, its points in the template's own
   * coordinates. Only the polygons' triangle pipeline is instanced; vertices, lines and
   * edges are drawn once. Without a vertex hook every instance lands in the same place.
   */
  vtkSetClampMacro(NumberOfInstances, int, 1, VTK_INT_MAX);
  vtkGetMacro(NumberOfInstances, int);
  ///@}

  ///@{
  /**
   * The bounds of what the mapper draws, when a vertex hook places the points where the
   * input does not say (instances of a template, or points moved by a shader): GetBounds()
   * returns these, for the camera and the cullers, and the input's cells are not walked.
   * Uninitialized (the default): the input's bounds.
   */
  vtkSetVector6Macro(DrawnBounds, double);
  vtkGetVector6Macro(DrawnBounds, double);
  ///@}

protected:
  vtkWebGPUPolyDataMapper();
  ~vtkWebGPUPolyDataMapper() override;

  /**
   * Called in GetBounds(). When this method is called, the consider the input
   * to be updated depending on whether this->Static is set or not. This method
   * simply obtains the bounds from the data-object and returns it.
   */
  void ComputeBounds() override;

  int NumberOfInstances = 1;
  double DrawnBounds[6] = { 1.0, -1.0, 1.0, -1.0, 1.0, -1.0 };

  /**
   * Record draw calls in the render pass encoder. It also sets the bind group, graphics pipeline to
   * use before making the draw calls.
   */
  void RecordDrawCommands(
    vtkRenderer* renderer, vtkActor* actor, const WGPURenderPassEncoder& passEncoder);
  void RecordDrawCommands(
    vtkRenderer* renderer, vtkActor* actor, const WGPURenderBundleEncoder& bundleEncoder);

  /**
   * Draw the surface into the depth attachment only, so the points drawn
   * afterwards for a point selection are hidden where the surface covers them.
   * Without it a selection also returns the points on the far side of the object.
   */
  void RecordPointSelectionDepthPass(
    vtkRenderer* renderer, vtkActor* actor, const WGPURenderPassEncoder& passEncoder);
  void RecordPointSelectionDepthPass(
    vtkRenderer* renderer, vtkActor* actor, const WGPURenderBundleEncoder& bundleEncoder);

  /**
   * Looks at the point/cell data of `vtkPolyData` object and determines
   * which attributes are available. Scalars should have been mapped if required.
   */
  virtual void DeducePointCellAttributeAvailability();

  // Mesh order must match the shared point and cell buffers.
  virtual std::vector<vtkPolyData*> GetBoundaryEdgeInputs();
  bool UpdateBoundaryEdges(vtkRenderer* renderer, vtkActor* actor);
  bool HasBoundaryEdges() const;
  WGPUBindGroup GetMeshAttributeBindGroup(vtkRenderer* renderer, vtkActor* actor);

  /**
   * Upload the clipping planes in the model coordinates of `actor`, computed in
   * double precision. Returns true when the actor's bindings changed, so that
   * recorded draw commands must be recorded again.
   */
  bool UpdateClippingPlanesBuffer(vtkWebGPUConfiguration* wgpuConfiguration, vtkActor* actor);
  void ReplaceShaderBoundaryBindings(
    GraphicsPipelineType pipelineType, std::string& vss, std::string& fss);
  std::unique_ptr<vtkWebGPUBoundaryEdges> BoundaryEdges;
  // Storage buffers per stage in the mesh and topology layouts, without the
  // boundary bindings. Recounted when the graphics pipelines are rebuilt.
  std::array<std::uint32_t, 2> BoundaryStorageBufferCounts{};
  bool BoundaryStorageBufferCountsValid = false;

  /**
   * Allow subclasses to customize the entries in the bind group layout corresponding to
   * GROUP_MESH
   */
  virtual std::vector<WGPUBindGroupLayoutEntry> GetMeshBindGroupLayoutEntries();

  /**
   * Allow subclasses to customize the entries in the bind group layout corresponding to
   * GROUP_TOPOLOGY
   */
  virtual std::vector<WGPUBindGroupLayoutEntry> GetTopologyBindGroupLayoutEntries(
    bool homogeneousCellSize, bool useEdgeArray);

  /**
   * Allow subclasses to customize the entries in the bind group corresponding to
   * GROUP_MESH
   */
  virtual std::vector<WGPUBindGroupEntry> GetMeshBindGroupEntries();

  /**
   * Allow subclasses to customize the entries in the bind group corresponding to
   * GROUP_TOPOLOGY
   */
  virtual std::vector<WGPUBindGroupEntry> GetTopologyBindGroupEntries(
    vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType,
    bool homogeneousCellSize, bool useEdgeArray);

  /**
   * Returns the size of the 'sub-buffer' within the whole point data SSBO for the given attribute
   */
  virtual unsigned long GetPointAttributeByteSize(
    vtkWebGPUPolyDataMapper::PointDataAttributes attribute);

  /**
   * Returns the size of the 'sub-buffer' within the whole cell data SSBO for the given attribute
   */
  virtual unsigned long GetCellAttributeByteSize(
    vtkWebGPUPolyDataMapper::CellDataAttributes attribute);

  /**
   * Return true if the mapper should release graphics resources from previous
   * render during the `vtkWebGPURenderer::RenderStageEnum::SyncDeviceResources` stage.
   */
  virtual bool ShouldReleaseGraphicsResourcesOnSync();

  /**
   * Set all point/cell buffer's `Touched` flag to false.
   */
  virtual void BeginUpdateMeshGeometryBuffers();
  /**
   * Creates buffers as needed and updates them with point/cell attributes,
   * topology, draw parameters.
   *
   * This function enqueues a `BufferWrite` command on the device queue for all buffers
   * whose data is outdated.
   * Note that internally, dawn uses a staging ring buffer, as a result, vtk arrays are copied
   * into that host-side buffer and kept alive until uploaded.
   */
  virtual void UpdateMeshGeometryBuffers(vtkWebGPUConfiguration* wgpuConfiguration);

  /**
   * Timestamp the buffers whose `Touched` flag is true.
   */
  virtual void EndUpdateMeshGeometryBuffers();

  ///@{
  /**
   * Point coordinates are converted to 32-bit floats for the GPU, which cannot tell apart points
   * that are close together far from the origin. Before the conversion, the mapper subtracts
   * `CoordinateShift` from every point, in double precision, and the actor adds it back to its
   * model to world matrix, also in double precision, before that matrix is converted to float.
   *
   * `UpdateCoordinateShift()` chooses the shift from the `VBOShiftScaleMethod`: the camera's focal
   * point or near plane, the center of the bounds that `GetCoordinateShiftBounds()` returns, or
   * zero. It returns whether the shift changed, and passes it to the actor. A subclass whose
   * positions do not go through the actor's model to world matrix alone returns false from
   * `GetCoordinateShiftBounds()`, to never shift.
   *
   * The camera methods compute a shift from an actor and a camera, but a mapper has one copy of
   * the points. When several actors or renderers share a mapper, the first one to synchronize in a
   * frame of the render window chooses the shift, and the others use it too.
   */
  virtual bool GetCoordinateShiftBounds(double bounds[6]);
  bool UpdateCoordinateShift(vtkRenderer* renderer, vtkActor* actor);
  double CoordinateShift[3] = { 0.0, 0.0, 0.0 };
  // When a camera method last chose the shift.
  vtkTimeStamp CameraShiftTime;
  ///@}

  /**
   * Ensures that the input data is valid and ready for processing.
   * Returns true if the input is valid, false otherwise.
   */
  virtual bool EnsureInput();

  /**
   * Updates the connectivity related buffers.
   */
  virtual void UpdateMeshTopologyBuffers(
    vtkWebGPUConfiguration* wgpuConfiguration, vtkProperty* displayProperty);

  virtual std::vector<WGPUVertexBufferLayout> GetVertexBufferLayouts() { return {}; }

  virtual void SetVertexBuffers(const WGPURenderPassEncoder& vtkNotUsed(passEncoder)) {}
  virtual void SetVertexBuffers(const WGPURenderBundleEncoder& vtkNotUsed(bundleEncoder)) {}

  /**
   * Generates vertex and fragment shader code
   */
  virtual void ApplyShaderReplacements(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);

  virtual bool BuildSlangShaders(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor,
    GraphicsPipelineType pipelineType, std::string& wgsl);

  bool PrepareSlangShaders(vtkWebGPUActor* actor, vtkRenderer* renderer);

  virtual std::vector<std::pair<std::string, std::string>> GetSlangDefines(
    vtkWebGPUActor* actor, GraphicsPipelineType pipelineType);
  virtual const char* GetSlangProgramSource();
  static vtkMTimeType GetShaderStateMTime(vtkActor* actor);
  bool SlangShadersEnabled = false;
  std::string SlangUnsupportedCustomizations;
  std::string SlangIgnoredSpecializations;
  std::string SlangCompileError;
  // Warn once that the SlangKit library cannot shadow the lit primitives.
  bool WarnedAboutShadowHook = false;

  virtual void ReplaceShaderConstantsDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderActorDef(GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer,
    vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderClippingPlanesDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderCustomDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);

  virtual void ReplaceShaderRendererBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderActorBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderClippingPlanesBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderMeshAttributeBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderCustomBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderTopologyBindings(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);
  virtual void ReplaceShaderVertexOutputDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss, std::string& fss);

  virtual void ReplaceVertexShaderInputDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderMainStart(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderCamera(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderNormalTransform(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderVertexId(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderPrimitiveId(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderCellId(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderPosition(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderClippingPlanes(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderPositionVC(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderPicking(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderColors(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderUVs(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderEdges(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderNormals(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderTangents(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);
  virtual void ReplaceVertexShaderMainEnd(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& vss);

  /**
   * Whether this draw appends its fragments to the renderer's deep framebuffer
   * rather than writing to the color attachment.
   */
  static bool UsesDeepFramebuffer(vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor);

  /**
   * Whether the renderer draws the depth of the opaque occluders into a shadow map, which leaves
   * out what is translucent.
   */
  static bool IsDrawingOpaqueShadowMap(vtkRenderer* renderer);

  /**
   * Whether the renderer draws the maps of the translucent occluders, the depth of the nearest one
   * or the light that they let through, which leave out what is opaque.
   */
  static bool IsDrawingTranslucentShadowMap(vtkRenderer* renderer);

  /**
   * Whether draw commands should be recorded in the pass being recorded now.
   * Deep framebuffer geometry is recorded only in the translucent pass, because
   * a mapper asked to render in both would otherwise append every fragment
   * twice. Ordinary blending does not notice - the second draw loses the depth
   * test - but A-buffer fragments discard and so never write depth.
   */
  static bool ShouldRecordDrawCommands(vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor);

  /**
   * Whether a hardware selection of points is in progress. A point id is only
   * meaningful for a drawn point, so the mapper then draws the points of its
   * cells rather than the cells, and writes point ids into the attribute id
   * channel, as the OpenGL mapper does.
   */
  static bool IsSelectingPoints(vtkWebGPURenderer* wgpuRenderer);

  /**
   * Whether the fragment shader needs to replace the rasterized depth. Ordinary
   * triangles can use fixed-function depth when coincident topology is off.
   */
  virtual bool UsesFragmentDepth(
    GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer, vtkWebGPUActor* actor);

  /**
   * Use indexed triangles only when point attributes completely determine each vertex.
   * Per-cell IDs are then generated from the fragment primitive index.
   */
  virtual bool UsesIndexedTriangles(
    GraphicsPipelineType pipelineType, vtkWebGPURenderer* renderer, vtkWebGPUActor* actor);

  /**
   * Whether the fragment shaders color the fragments with the texture of the actor: its own, or
   * else the only color texture of a property that is not physically based. The pipelines of the
   * shadow maps discard the fragments where it has an opacity of 0. A subclass whose
   * ReplaceFragmentShaderColors() does not sample it returns false.
   */
  virtual bool SamplesActorTexture(vtkWebGPUActor* actor) const;

  virtual void ReplaceFragmentShaderOutputDef(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);

  virtual void ReplaceFragmentShaderMainStart(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderClippingPlanes(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderColors(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderNormals(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderEdges(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderLights(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderPicking(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderCoincidentOffset(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);
  virtual void ReplaceFragmentShaderMainEnd(GraphicsPipelineType pipelineType,
    vtkWebGPURenderer* renderer, vtkWebGPUActor* actor, std::string& fss);

  /**
   * Whether shaders must be built to target the specific pipeline.
   * If true, shaders will be built and draw commands will be recorded for the pipeline.
   * If false, shaders will not be built and no draw commands will be recorded for the pipeline.
   *
   * Subclasses may override to return false for pipelines that they do not wish to
   * support.
   */
  virtual bool IsPipelineSupported(GraphicsPipelineType vtkNotUsed(pipelineType)) { return true; }
  static bool IsPipelineForHomogeneousCellSize(GraphicsPipelineType pipelineType);

  /**
   * A graphics pipeline together with the topology bind groups it draws from.
   */
  struct ActivePipeline
  {
    GraphicsPipelineType Type;
    std::vector<vtkWebGPUCellToPrimitiveConverter::TopologySourceType> BindGroupTypes;
    // Vertices drawn on top of a surface or wireframe use their own draw call arguments.
    bool DrawAsVertices = false;
  };

  /**
   * Gather necessary pipelines to draw the actor in the correct order. A pipeline is included if
the actor's display properties select it and it matches the required topology sources.
   */
  std::vector<ActivePipeline> CollectActivePipelines(vtkActor* actor, int representation);

  /**
   * Get the primitive topology type that should be used for the given pipeline.
   */
  virtual WGPUPrimitiveTopology GetPrimitiveTopologyForPipeline(GraphicsPipelineType pipelineType);

  struct DrawCallArgs
  {
    std::uint32_t VertexOffset = 0;
    std::uint32_t VertexCount = 0;
    std::uint32_t InstanceOffset = 0;
    std::uint32_t InstanceCount = 0;
  };
  virtual DrawCallArgs GetDrawCallArgs(GraphicsPipelineType pipelineType,
    vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType);
  virtual DrawCallArgs GetDrawCallArgsForDrawingVertices(
    vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType);

  /**
   * Create a bind group for the point and cell attributes of a mesh. It has three bindings.
   * See `vtkWebGPUPolyDataMapper::GetMeshBindGroupLayoutEntries()` for the types of these bindings.
   */
  WGPUBindGroup CreateMeshAttributeBindGroup(const WGPUDevice& device, const std::string& label);

  /**
   * Create a bind group for the primitives of a mesh. It has 2 bindings.
   * See `vtkWebGPUPolyDataMapper::GetTopologyBindGroupLayoutEntries()` for the types of these
   * bindings.
   */
  WGPUBindGroup CreateTopologyBindGroup(const WGPUDevice& device, const std::string& label,
    vtkWebGPUCellToPrimitiveConverter::TopologySourceType topologySourceType);

  struct AttributeBuffer
  {
    WGPUBuffer Buffer = nullptr;
    uint64_t Size = 0;
    uint64_t Watermark = 0;
    bool Touched = false;
    // What each upload since BeginUpdateMeshGeometryBuffers() wrote, and where. A batched
    // mapper writes several meshes into one buffer.
    struct Upload
    {
      // Weak, so that an array allocated at the address of a freed one does not compare equal.
      vtkWeakPointer<vtkDataArray> Array;
      uint64_t Offset = 0;
    };
    std::vector<Upload> Uploads;
    std::size_t NumberOfUploads = 0;

    /**
     * Record `array` as the next upload, at the current watermark, and return whether it must
     * be written. Besides arrays modified after `buildTime`, that includes an array that
     * replaced the one written last time, which can be older than the buffer contents.
     */
    bool RecordUpload(vtkDataArray* array, vtkMTimeType buildTime);
  };
  AttributeBuffer PointBuffers[POINT_NB_ATTRIBUTES];
  AttributeBuffer CellBuffers[CELL_NB_ATTRIBUTES];
  struct ClippingPlanesState
  {
    vtkTypeFloat32 PlaneEquations[6][4]{};
    vtkTypeUInt32 PlaneCount = 0;
  };
  ///@{
  /**
   * Clipping planes of the actor synchronized last, in its model coordinates, and
   * the buffer that holds them. Each actor owns its buffer; mesh bind groups bind
   * `ClippingPlanesBuffer` when they are created.
   */
  ClippingPlanesState ClippingPlanesData;
  WGPUBuffer ClippingPlanesBuffer = nullptr;
  ///@}

  ///@{ Timestamps help reuse previous resources as much as possible.
  vtkTimeStamp CellAttributesBuildTimestamp[CELL_NB_ATTRIBUTES];
  vtkTimeStamp PointAttributesBuildTimestamp[POINT_NB_ATTRIBUTES];
  vtkTimeStamp ClippingPlanesBuildTimestamp;
  ///@}

  bool HasPointAttributes[POINT_NB_ATTRIBUTES];
  bool HasCellAttributes[CELL_NB_ATTRIBUTES];
  bool RebuildGraphicsPipelines = true;
  bool SelectingPoints = false;
  bool BuildingPointSelectionDepthPass = false;
  // The shaders being built for a shadow map: the depth of the actor, whose fragments keep their
  // discards and their depth, without colors, lights or ids, or the light that it lets through.
  // Neither writes to the deep framebuffer.
  enum class ShadowMapShaders
  {
    None,
    Depth,
    Transmittance
  };
  ShadowMapShaders BuildingShadowMapShaders = ShadowMapShaders::None;
  // Whether the shaders being built write to the deep framebuffer.
  bool BuildsDeepFramebufferShaders(vtkWebGPURenderer* wgpuRenderer, vtkWebGPUActor* wgpuActor)
  {
    return this->BuildingShadowMapShaders == ShadowMapShaders::None &&
      vtkWebGPUPolyDataMapper::UsesDeepFramebuffer(wgpuRenderer, wgpuActor);
  }
  // used by RenderPiece and functions it calls to reduce
  // calls to get the input and allow for rendering of
  // other polydata when this mapper is run in batch mode
  vtkPolyData* CurrentInput = nullptr;
  vtkSmartPointer<vtkWebGPUShaderProperty> SlangShaderProperty;
  // What PrepareSlang prepares, while it fires UpdateShaderEvent.
  vtkRenderer* CurrentRenderer = nullptr;
  vtkActor* CurrentActor = nullptr;
  // When SlangShaderProperty was last set: a property set again, even one older than the
  // actor's state, changes the shaders.
  vtkTimeStamp SlangShaderPropertyTime;
  // Input supplied directly by a helper mapper, such as a glyph source mesh.
  vtkPolyData* CachedInput = nullptr;
  vtkSmartPointer<vtkWebGPUTexture> ColorTextureHostResource;

  // 1 bind group for this polydata's `vtkPoints`, `vtkPointData` and `vtkCellData`
  WGPUBindGroup MeshAttributeBindGroup = nullptr;
  std::vector<std::uint32_t> MeshAttributeDynamicOffsets;

  struct TopologyBindGroupInfo
  {
    // buffer for point ids.
    WGPUBuffer ConnectivityBuffer = nullptr;
    // buffer for the cell ids.
    WGPUBuffer CellIdBuffer = nullptr;
    // buffer for edge array. this lets fragment shader hide internal edges of a polygon
    // when edge visibility is turned on.
    WGPUBuffer EdgeArrayBuffer = nullptr;
    // uniform buffer for cell id offset.
    WGPUBuffer CellIdOffsetUniformBuffer = nullptr;
    // bind group for connectivity and cell_id_offset when the cell size is homogeneous,
    // otherwise for connectivity, cell_ids and, when edges are drawn, edge_array.
    WGPUBindGroup BindGroup = nullptr;
    // maximum number of vertices in a cell
    vtkTypeUInt32 MaxCellSize = 0;
    // vertexCount for draw call.
    vtkTypeUInt32 VertexCount = 0;
    // composite vertex offset and counts for drawing composite data, used instead of the
    // `VertexCount` above
    std::vector<std::pair<vtkTypeUInt32, vtkTypeUInt32>> VertexOffsetAndCounts;
  };

  enum BindingGroup : int
  {
    GROUP_RENDERER = 0,
    GROUP_ACTOR = 1,
    GROUP_TEXTURES = GROUP_ACTOR,
    GROUP_MESH = 2,
    // Clipping planes are bound to the same group as the mesh attributes
    // because they vary based on the mapper's shift/scale and the actor's
    // transformation matrix.
    GROUP_CLIPPING_PLANES = GROUP_MESH,
    GROUP_TOPOLOGY = 3,
    GROUP_NB_BINDGROUPS = 4
  };
  static_assert(GROUP_NB_BINDGROUPS <= 4,
    "Number of bind groups exceeds 4! Most devices can support only up to 4 bind groups");
  std::array<std::uint32_t, GROUP_NB_BINDGROUPS> NumberOfBindings = {};
  vtkNew<vtkWebGPUCellToPrimitiveConverter> CellConverter;
  TopologyBindGroupInfo
    TopologyBindGroupInfos[vtkWebGPUCellToPrimitiveConverter::NUM_TOPOLOGY_SOURCE_TYPES] = {};
  ///@{
  /**
   * Keys of the pipelines of the actor that last built its pipelines.
   */
  std::string GraphicsPipelineKeys[GFX_PIPELINE_NB_TYPES] = {};
  std::string PointSelectionDepthKeys[GFX_PIPELINE_NB_TYPES] = {};
  std::string ShadowMapKeys[GFX_PIPELINE_NB_TYPES] = {};
  std::string ShadowTransmittanceKeys[GFX_PIPELINE_NB_TYPES] = {};
  ///@}

private:
  vtkWeakPointer<vtkPolyData> LastInput;

  vtkWebGPUPolyDataMapper(const vtkWebGPUPolyDataMapper&) = delete;
  void operator=(const vtkWebGPUPolyDataMapper&) = delete;
  friend class vtkWebGPUComputeRenderBuffer;
  friend class vtkWebGPUActor;
  friend class vtkWebGPURenderer;
  // For the batched mapper to synchronize the pipelines of every actor that shares it
  friend class vtkWebGPUBatchedPolyDataMapper;
  // For the shadow maps to follow the buffers that compute passes write
  friend class vtkWebGPUShadowMaps;

  /**
   * Whether the pipeline lights its primitives with the current property: the lighting condition
   * of GetPrimitiveLightingCondition(), with the sphere and tube flags of the property.
   */
  bool LightsPrimitives(GraphicsPipelineType pipelineType, vtkProperty* property) const;

  /** Shader expression enabling lighting for primitives with supplied or generated normals. */
  const char* GetPrimitiveLightingCondition(
    GraphicsPipelineType pipelineType, vtkProperty* property) const;

  /**
   * Bit field of the shading features of an actor that select a shader variant. The graphics
   * pipelines are rebuilt when it changes.
   */
  static vtkTypeUInt32 GetShadingFeatures(vtkActor* actor, vtkRenderer* renderer);

  /**
   * Release the buffers and bind groups in `TopologyBindGroupInfos`. The mapper owns a reference
   * to each of them.
   */
  void ReleaseTopologyBindGroupInfos();

  /**
   * Returns the WGPUBuffer containing the point data attributes of this mapper
   */
  WGPUBuffer GetPointDataWGPUBuffer(PointDataAttributes attribute)
  {
    return this->PointBuffers[attribute].Buffer;
  }

  /**
   * Returns the WGPUBuffer containing the cell data attributes of this mapper
   */
  WGPUBuffer GetCellDataWGPUBuffer(CellDataAttributes attribute)
  {
    return this->CellBuffers[attribute].Buffer;
  }

  /**
   * Writes the attribute array into a webgpu buffer..
   */
  void UploadAttributeToGPUBuffer(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkDataArray* dataArray, PointDataAttributes attributeType, float denominator = 1.0f);
  void UploadAttributeToGPUBuffer(vtkWebGPUConfiguration* wgpuConfiguration,
    vtkDataArray* dataArray, CellDataAttributes attributeType, float denominator = 1.0f);

  /**
   * Get whether the graphics pipeline needs rebuilt.
   * This method checks MTime of the vtkActor's vtkProperty instance against the build timestamp of
   * the graphics pipeline.
   */
  bool GetNeedToRebuildGraphicsPipelines(vtkActor* actor, vtkRenderer* renderer,
    bool usesDeepFramebuffer, vtkTypeUInt32 triangleFragmentDepth);

  /**
   * This method keeps track of few properties of the actor which when changed,
   * require rebuilding a render bundle. For example, if representation changed
   * from wireframe to surface, the last set of draw commands were recorded using
   * the SurfaceMesh pipeline. In order to draw wireframes, the render bundle
   * will need to be rebuilt using the wireframe pipeline instead.
   *
   * This method returns true if the cached properties have changed or the properties of the actor
   * are cached for the first time, false otherwise.
   */
  bool CacheActorRendererProperties(vtkActor* actor, vtkRenderer* renderer,
    bool usesDeepFramebuffer, vtkTypeUInt32 triangleFragmentDepth);

  /**
   * Builds the graphics pipelines of this actor when they are out of date and records that the
   * actor synchronized this mapper in the current render pass. The mesh buffers are left as
   * they are.
   */
  void SynchronizeActorPipelines(vtkRenderer* renderer, vtkActor* actor);

  /**
   * Which triangle pipelines write the fragment depth for this actor: bit 0 is set for
   * GFX_PIPELINE_TRIANGLES and bit 1 for GFX_PIPELINE_TRIANGLES_HOMOGENEOUS_CELL_SIZE.
   */
  vtkTypeUInt32 GetTriangleFragmentDepth(vtkWebGPURenderer* renderer, vtkWebGPUActor* actor);

  /**
   * Reset the internal `Has{Point,Cell}Attribute` booleans to `false`.
   */
  void ResetPointCellAttributeState();

  /**
   * Create a bind group layout for the mesh attribute bind group.
   */
  WGPUBindGroupLayout CreateMeshAttributeBindGroupLayout(
    const WGPUDevice& device, const std::string& label);

  /**
   * Create a bind group layout for the `TopologyRenderInfo::BindGroup`
   */
  WGPUBindGroupLayout CreateTopologyBindGroupLayout(const WGPUDevice& device,
    const std::string& label, bool homogeneousCellSize, bool useEdgeArray);

  /**
   * Returns the size in bytes of one element of the given attribute.
   * 4 * sizeof(float) for an RGBA color attribute for example
   */
  unsigned long GetPointAttributeElementSize(
    vtkWebGPUPolyDataMapper::PointDataAttributes attribute);

  /**
   * Returns the size in bytes of one element of the given attribute.
   * 4 * sizeof(float) for an RGBA color attribute for example
   */
  unsigned long GetCellAttributeElementSize(vtkWebGPUPolyDataMapper::CellDataAttributes attribute);

  /**
   * Calculates the size of a buffer that is large enough to contain
   * all the values from the point attributes. See vtkWebGPUPolyDataMapper::PointDataAttributes
   * for the kinds of attributes.
   */
  unsigned long GetExactPointBufferSize(PointDataAttributes attribute);

  /**
   * Calculates the size of a buffer that is large enough to contain
   * all the values from the cell attributes. See vtkWebGPUPolyDataMapper::CellDataAttributes
   * for the kinds of attributes.
   */
  unsigned long GetExactCellBufferSize(CellDataAttributes attribute);

  /**
   * Allocates GPU memory for point and cell attributes.
   */
  bool AllocateAttributeBuffers(vtkWebGPUConfiguration* wgpuConfiguration);

  /**
   * Get the name of the graphics pipeline type as a string.
   */
  const char* GetGraphicsPipelineTypeAsString(GraphicsPipelineType graphicsPipelineType);

  /**
   * Creates the graphics pipeline. Rendering state is frozen after this point.
   * The build timestamp is recorded in `GraphicsPipelineBuildTimestamp`.
   */
  void SetupGraphicsPipelines(const WGPUDevice& device, vtkRenderer* renderer, vtkActor* actor);

  /**
   * List of the RenderBuffers created by calls to AcquirePointAttributeComputeRenderBuffer(). This
   * list is used in the vtkWebGPURenderer where these render buffers are actually going to be set
   * up / created on the device.
   * This list only contains buffers that have been set up. Their compute passes own them: the
   * mapper does not keep them once the passes release them.
   */
  std::vector<vtkWeakPointer<vtkWebGPUComputeRenderBuffer>> SetupComputeRenderBuffers;

  /**
   * Compute render buffers that yet have to be set up on their compute pipelines
   */
  std::unordered_set<vtkSmartPointer<vtkWebGPUComputeRenderBuffer>> NotSetupComputeRenderBuffers;

  /**
   * Order in which the point data attributes are concatenated into the mapper mesh SSBO
   */
  const PointDataAttributes PointDataAttributesOrder[PointDataAttributes::POINT_NB_ATTRIBUTES] = {
    PointDataAttributes::POINT_POSITIONS, PointDataAttributes::POINT_COLORS,
    PointDataAttributes::POINT_NORMALS, PointDataAttributes::POINT_TANGENTS,
    PointDataAttributes::POINT_UVS, PointDataAttributes::POINT_COLOR_UVS
  };

  /**
   * Order in which the cell data attributes are concatenated into the mapper mesh SSBO
   */
  const CellDataAttributes CellDataAttributesOrder[CellDataAttributes::CELL_NB_ATTRIBUTES] = {
    CellDataAttributes::CELL_COLORS, CellDataAttributes::CELL_NORMALS
  };

  // Cache these so that subsequent executions of UpdateMeshGeometryBuffers() do not unnecessarily
  // invoke MapScalars().
  int LastScalarMode = -1;
  bool LastScalarVisibility = false;
  std::size_t PipelineGeneration = 0;
  using PipelineKeys = std::array<std::string, GFX_PIPELINE_NB_TYPES>;
  struct ActorState
  {
    bool LastActorBackfaceCulling = false;
    bool LastActorFrontfaceCulling = false;
    bool LastVertexVisibility = false;
    int LastRepresentation = VTK_SURFACE;
    bool LastUsesDeepFramebuffer = false;
    bool LastWidePoints = false;
    bool LastWideLines = false;
    vtkProperty::LineJoinType LastLineJoin = vtkProperty::LineJoinType::NoJoin;
    bool LastSelectingPoints = false;
    vtkTypeUInt32 LastShadingFeatures = 0;
    vtkMTimeType LastShaderPropertyMTime = 0;
    vtkTypeUInt32 LastTriangleFragmentDepth = 0;
    bool LastIndexedTriangles = false;
    // A render bundle records the draw's instance count.
    int LastNumberOfInstances = 1;
    std::size_t LastPipelineGeneration = 0;
    PipelineKeys GraphicsPipelineKeys = {};
    PipelineKeys PointSelectionDepthKeys = {};
    PipelineKeys ShadowMapKeys = {};
    PipelineKeys ShadowTransmittanceKeys = {};
    // When the actor last synchronized this mapper, compared with the renderer's sync time.
    vtkTimeStamp SyncTime;
    // The renderer of the key, which may be destroyed while the state is kept.
    vtkWeakPointer<vtkRenderer> Renderer;
  };
  std::map<std::pair<vtkActor*, vtkRenderer*>, ActorState> CachedActorRendererProperties;

  // The pipelines built for each GraphicsPipelineType: those of the frame, those of the depth pass
  // of a point selection, those that draw the depth of a shadow map, without color targets, and
  // those that draw the light that a translucent actor lets through into a shadow map.
  enum class PipelineVariant
  {
    Frame,
    PointSelectionDepth,
    ShadowMap,
    ShadowTransmittance
  };

  /**
   * Keys of the pipelines that draw this actor, indexed by GraphicsPipelineType. An actor that
   * synchronized this mapper in the current render pass uses the pipelines built for it.
   * Otherwise it uses those of the actor that last built its pipelines.
   */
  const std::string* GetActorPipelineKeys(
    vtkRenderer* renderer, vtkActor* actor, PipelineVariant variant = PipelineVariant::Frame) const;

  /**
   * The variant of the pipelines that draw into the current render pass of the renderer.
   */
  static PipelineVariant GetRecordedPipelineVariant(vtkRenderer* renderer);

  // Actors sharing this mapper clip in their own model coordinates. Each one
  // binds its own planes through its own mesh bind group.
  struct ActorClippingPlanes
  {
    vtkWeakPointer<vtkActor> Actor;
    ClippingPlanesState Data;
    WGPUBuffer Buffer = nullptr;
    WGPUBindGroup BindGroup = nullptr;
    unsigned long DeleteObserver = 0;
    bool Uploaded = false;
  };
  std::map<vtkActor*, ActorClippingPlanes> ClippingPlanesPerActor;
  // Set when an actor in ClippingPlanesPerActor is destroyed, so that the next
  // sync drops its entry without scanning the map on every sync.
  bool ClippingActorDeleted = false;
  void OnClippingActorDeleted() { this->ClippingActorDeleted = true; }
  void ReleaseClippingPlanes(bool destroyBuffers = true);
  void ReleaseClippingPlanesBindGroups();

  /**
   * The state of an actor that synchronized this mapper in the current render pass, else null.
   */
  const ActorState* GetCurrentActorState(vtkRenderer* renderer, vtkActor* actor) const;

  /**
   * Whether the triangle pipeline among GetActorPipelineKeys() was built for indexed draws.
   */
  bool GetActorIndexedTriangles(vtkRenderer* renderer, vtkActor* actor) const;

  // Whether the triangle pipeline among GraphicsPipelineKeys was built for indexed draws.
  bool IndexedTriangles = false;
};
#define vtkWebGPUPolyDataMapper_OVERRIDE_ATTRIBUTES                                                \
  vtkWebGPUPolyDataMapper::CreateOverrideAttributes()
VTK_ABI_NAMESPACE_END
#endif
