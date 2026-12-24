// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkAnariSceneGraph
 * @brief   links vtkRenderers to ANARI
 *
 * This class acts as a root node managing an anari::Frame and everything
 * within it. The anari::Frame is the top-level object to render images using
 * ANARI, containing the anari::Camera, anari::World, and anari::Renderer all
 * from a particular anari::Device. vtkAnariSceneGraph expects to be given
 * the anari::Device and anari::Renderer externally, which are managed by
 * other classes which use vtkAnariSceneGraph (e.g. vtkAnariPass and
 * vtkAnariWindowNode). vtkAnariSceneGraph expects to be given a valid
 * anari::Device before any scene graph traversals occur.
 *
 *  @par Thanks:
 *  Kevin Griffin kgriffin@nvidia.com for creating and contributing the class
 *  and NVIDIA for supporting this work.
 */

#ifndef vtkAnariSceneGraph_h
#define vtkAnariSceneGraph_h

#include "vtkRendererNode.h"
#include "vtkRenderingAnariCoreModule.h" // For export macro
#include "vtkSmartPointer.h"             // For vtkSmartPointer

#include <anari/anari_cpp.hpp> // For ANARI handles

#include <memory> // For std::shared_ptr
#include <vector> // For std::vector

VTK_ABI_NAMESPACE_BEGIN

class vtkInformationIntegerKey;
class vtkInformationDoubleKey;
class vtkInformationObjectBaseKey;
class vtkInformationStringKey;
class vtkInformationDoubleVectorKey;
class vtkAnariSceneGraphInternals;
class vtkDataArray;
class vtkHardwareSelector;
class vtkIdTypeArray;
class vtkProp;
class vtkRenderer;
class vtkAnariRenderer;
class vtkAnariDevice;
class vtkRenderMaterialLibrary;

class VTKRENDERINGANARICORE_EXPORT vtkAnariSceneGraph : public vtkRendererNode
{
public:
  static vtkAnariSceneGraph* New();
  vtkTypeMacro(vtkAnariSceneGraph, vtkRendererNode);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Builds objects for this renderer.
   */
  void Build(bool prepass) override;

  /**
   * Traverse graph in ANARI's preferred order and render
   */
  void Render(bool prepass) override;

  /**
   * Invalidates cached rendering data.
   */
  void Invalidate(bool prepass) override;

  // state beyond rendering core...

  /**
   * When passing 'true', the renderer will skip actually rendering frame. This
   * is for when an application wants to externally use the anari::World in
   * their own non-VTK viewport using their own anari::Frame/Renderer/Camera,
   * but still wants VTK to manage the contents of the anari::World.
   */
  void SetUpdateWorldOnly(bool onlyUpdateWorld = false);

  /**
   * Set the number of frames to render which are accumulated to result in a
   * better converged image.
   * \ingroup InformationKeys
   */
  static vtkInformationIntegerKey* ACCUMULATION_COUNT();

  //@{
  /**
   * Convenience method to set/get ACCUMULATION_COUNT on a vtkRenderer.
   */
  static void SetAccumulationCount(vtkRenderer* renderer, int);
  static int GetAccumulationCount(vtkRenderer* renderer);
  //@}

  /**
   * used to make the renderer add ANARI's content onto GL rendered
   * content on the window
   * \ingroup InformationKeys
   */
  static vtkInformationIntegerKey* COMPOSITE_ON_GL();

  //@{
  /**
   * Convenience method to set/get COMPOSITE_ON_GL on a vtkRenderer.
   */
  static void SetCompositeOnGL(vtkRenderer* renderer, int);
  static int GetCompositeOnGL(vtkRenderer* renderer);
  //@}

  /**
   * Accessed by the AnariLightNode to add an ANARILight to the world.
   * Lights in ANARI are virtual objects that emit light into the world and
   * thus illuminate objects.
   */
  void AddLight(anari::Light);

  /**
   * Accessed by the AnariPolyDataMapperNode to an ANARISurface to the world.
   * Geometries are matched with appearance information through Surfaces.
   * These take a geometry, which defines the spatial representation, and
   * applies either full-object or per-primitive color and material information.
   */
  void AddSurface(anari::Surface);

  /**
   * What a hardware selection reports for the pixels of a surface.
   */
  struct SelectionInfo
  {
    /**
     * The prop the surface draws.
     */
    vtkProp* Prop = nullptr;

    /**
     * The flat index of the block the surface draws.
     */
    unsigned int CompositeIndex = 0;

    ///@{
    /**
     * The cell of a primitive is its entry in Cells plus CellOffset, or its
     * index plus CellOffset when Cells is null.
     */
    std::shared_ptr<const std::vector<unsigned int>> Cells;
    vtkIdType CellOffset = 0;
    ///@}

    ///@{
    /**
     * Arrays of the cell data that hold the id and the composite index to
     * report for each cell, in place of the ones above. See
     * vtkPolyDataMapper::SetCellIdArrayName() and SetCompositeIdArrayName().
     * CellIds is any integral array with one component.
     */
    vtkSmartPointer<vtkDataArray> CellIds;
    vtkSmartPointer<vtkDataArray> CompositeIds;
    ///@}
  };

  /**
   * Add an ANARISurface to the world along with what a hardware selection
   * reports for its pixels.
   */
  void AddSurface(anari::Surface, const SelectionInfo& selectionInfo);

  /**
   * Accessed by the AnariVolumeMapperNode to add Volumes to the world.
   * Volumes in ANARI represent volumetric objects (complementing surfaces),
   * enscapsulating spatial data as well as appearance information.
   */
  void AddVolume(anari::Volume);

  /**
   * Add an ANARIVolume to the world along with the prop it draws, which is
   * what a hardware selection reports for its pixels.
   */
  void AddVolume(anari::Volume, vtkProp* prop);

  /**
   * Accessed by the AnariCameraNode to set the ANARICamera on the ANARIFrame.
   */
  void SetCamera(anari::Camera);

  /**
   * Get the ANARI back-end device. A device is an object which provides the
   * implementation of all ANARI API calls outside of libraries.
   */
  vtkSmartPointer<vtkAnariDevice> GetDevice() const;

  /**
   * Get the currently set ANARI renderer.
   */
  vtkSmartPointer<vtkAnariRenderer> GetAnariRenderer() const;

  /**
   * Get the last rendered ColorBuffer
   */
  virtual const unsigned char* GetBuffer();

  /**
   * Get the last rendered ColorBuffer for in-place modification, e.g. to
   * draw overlays on top of the finished frame. The buffer is GetSize()
   * pixels, RGBA8, row 0 at the bottom. Returns nullptr when there is no
   * buffer yet. Overwritten by the next render.
   */
  unsigned char* GetWritableBuffer();

  /**
   * Get the last rendered ZBuffer
   */
  virtual const float* GetZBuffer();

  ///@{
  /**
   * Hardware selection. While the renderer has a selector, a frame also
   * renders the ids of the surfaces and volumes it shows, which needs the
   * ANARI_KHR_FRAME_CHANNEL_OBJECT_ID and ANARI_KHR_FRAME_CHANNEL_PRIMITIVE_ID
   * extensions.
   *
   * RenderSelectionBuffer() registers the props of \c propArray with
   * \c selector and draws, from the ids of the last frame, the buffer the
   * selector expects of its current pass. It returns false, with nothing
   * drawn in the buffer, when the ids are not available. The selection reports
   * props, blocks and cells. Points are not identified, so a selection of
   * points is empty.
   *
   * GetSelectionBuffer() returns that buffer. It is laid out as the color
   * buffer is.
   */
  bool RenderSelectionBuffer(
    vtkHardwareSelector* selector, vtkProp** propArray, int propArrayCount);
  const unsigned char* GetSelectionBuffer();
  ///@}

  // if you want to traverse your children in a specific order
  // or way override this method
  void Traverse(int operation) override;

  /**
   * Convenience method to get and downcast renderable.
   */
  vtkRenderer* GetRenderer();

  /**
   * Put my results into the correct place in the provided pixel buffer.
   */
  virtual void WriteLayer(unsigned char* buffer, float* zbuffer, int buffx, int buffy, int layer);

  /**
   * Indicate that a new RenderTraversal of children needs to occur next frame
   */
  void InvalidateSceneStructure();

  /**
   * Material Library attached to the renderer.
   * \ingroup InformationKeys
   */
  static vtkInformationObjectBaseKey* MATERIAL_LIBRARY();

  ///@{
  /**
   * Convenience method to set/get a material library on a vtkRenderer for
   * use with the ANARI renderer. The library is used to look up material
   * properties by name when rendering actors with SetMaterialName set.
   */
  static void SetMaterialLibrary(vtkRenderMaterialLibrary*, vtkRenderer* renderer);
  static vtkRenderMaterialLibrary* GetMaterialLibrary(vtkRenderer* renderer);
  ///@}

  /**
   * Get information key for material names.
   * \ingroup InformationKeys
   */
  static vtkInformationStringKey* MATERIAL_NAMES();

  /**
   * Reserve an Id which is unique to a render call.
   */
  int ReservePropId();

  /**
   * Convenience API to warn the user once per device per renderer per warning type.
   *
   * This saves the warning/error buffers to be filled each frame.
   */
  void WarningMacroOnce(vtkSmartPointer<vtkObject> caller, const std::string& warning);

protected:
  vtkAnariSceneGraph();
  ~vtkAnariSceneGraph() override;

  void InitAnariFrame(vtkRenderer* ren);
  void SetupAnariRendererParameters(vtkRenderer* ren);
  void InitAnariWorld();
  void UpdateAnariFrameSize();
  void UpdateAnariLights();
  void UpdateAnariSurfaces();
  void UpdateAnariVolumes();
  void CopyAnariFrameBufferData();
  bool RequestAnariIdChannels();
  void DebugOutputWorldBounds();
  void ResetReservedPropIds();

  vtkAnariSceneGraphInternals* Internal{ nullptr };

  vtkTimeStamp AnariSceneStructureModifiedMTime;
  vtkMTimeType AnariSceneConstructedMTime{ 0 };
  vtkTimeStamp AnariRendererModifiedTime;
  vtkMTimeType AnariRendererUpdatedTime{ 0 };

  std::map<std::string, std::vector<std::string>> IssuedWarnings;

private:
  vtkAnariSceneGraph(const vtkAnariSceneGraph&) = delete;
  void operator=(const vtkAnariSceneGraph&) = delete;

  void SetAnariDevice(vtkAnariDevice* ad);
  void SetAnariRenderer(vtkAnariRenderer* r);

  // only allow these classes to set the Anari device + renderer
  friend class vtkAnariPass;
  friend class vtkAnariRenderWindow;
};

VTK_ABI_NAMESPACE_END
#endif
