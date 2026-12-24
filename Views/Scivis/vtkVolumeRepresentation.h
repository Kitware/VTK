// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkVolumeRepresentation
 * @brief   Renders volumetric data using volume rendering.
 *
 * vtkVolumeRepresentation is a data representation that renders volumetric data
 * (vtkImageData, vtkRectilinearGrid, vtkUnstructuredGrid) using
 * vtkSmartVolumeMapper, which auto-selects the best available volume rendering
 * backend.  When no transfer functions are supplied it builds both from the
 * scalar range of the data, so a volume is visible before anything is
 * configured.
 *
 * The API here covers what it takes to make data visible and legible: which
 * array is drawn, the transfer functions it is drawn through, and shading.
 * Everything else is a property of the objects underneath, reachable through
 * GetVolumeProperty() and GetVolumeMapper(): ambient, diffuse, specular and
 * interpolation type on the property; blend mode and requested render mode on
 * the mapper.
 *
 * @par Internal pipeline:
 * @verbatim
 * Input (vtkImageData / vtkUnstructuredGrid)
 *   -> vtkSmartVolumeMapper (or the mapper delegate)
 *     -> vtkVolume
 * @endverbatim
 *
 * A mapper delegate (SetMapperDelegate()) draws in place of vtkSmartVolumeMapper,
 * on whatever backend it supports. With one, the input may also be a
 * vtkExternalDataObject, data the representation does not look into: its arrays,
 * bounds and ranges come from the object's Describe() and ComputeRange(), and the
 * delegate, given the array to draw (SetScalarMode(), SelectScalarArray()), draws
 * it.
 *
 * @sa vtkScivisDataRepresentation vtkScivisView vtkSurfaceRepresentation
 */

#ifndef vtkVolumeRepresentation_h
#define vtkVolumeRepresentation_h

#include "vtkNew.h" // For ivars
#include "vtkScivisDataRepresentation.h"
#include "vtkSmartPointer.h"      // For ivars
#include "vtkViewsScivisModule.h" // For export macro
#include "vtkWrappingHints.h"     // For VTK_MARSHALAUTO

#include <string> // For ivars

VTK_ABI_NAMESPACE_BEGIN
class vtkAbstractVolumeMapper;
class vtkActor;
class vtkColorTransferFunction;
class vtkCompositePolyDataMapper;
class vtkDataArray;
class vtkDataObjectSummary;
class vtkDataSet;
class vtkExternalDataObject;
class vtkExtractSelection;
class vtkGeometryFilterDispatcher;
class vtkPiecewiseFunction;
class vtkRenderWindow;
class vtkScalarsToColors;
class vtkSelection;
class vtkSmartVolumeMapper;
class vtkVolume;
class vtkVolumeProperty;

class VTKVIEWSSCIVIS_EXPORT VTK_MARSHALAUTO vtkVolumeRepresentation
  : public vtkScivisDataRepresentation
{
public:
  static vtkVolumeRepresentation* New();
  vtkTypeMacro(vtkVolumeRepresentation, vtkScivisDataRepresentation);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Whether volumes can be drawn in @a window.  Volume rendering is available
   * on the OpenGL backend only for now; a view on another backend (WebGPU)
   * refuses a volume representation rather than drawing nothing, or worse.
   */
  static bool CanRenderIn(vtkRenderWindow* window);

  /**
   * The representation stores its properties on the volume mapper and volume it
   * owns rather than in its own ivars.  Those objects are also reachable
   * through GetVolume() and friends, so the modified time reported here is the
   * latest of this object's own and theirs.
   */
  vtkMTimeType GetMTime() override;

  ///@{
  /**
   * Transfer functions for color and opacity.
   *
   * The representation builds both from the scalar range of its input the first
   * time it executes, and stops maintaining whichever one you set here.  The
   * getters always return the function actually in use, generated or your own;
   * before the first execution they return whatever the volume property was
   * constructed with.
   */
  void SetColorTransferFunction(vtkColorTransferFunction* ctf);
  vtkColorTransferFunction* GetColorTransferFunction();
  void SetScalarOpacity(vtkPiecewiseFunction* pf);
  vtkPiecewiseFunction* GetScalarOpacity();
  void SetScalarOpacityUnitDistance(double distance);
  double GetScalarOpacityUnitDistance();
  ///@}

  ///@{
  /**
   * Give a transfer function back to the representation: discard the one set
   * with SetColorTransferFunction() or SetScalarOpacity() and rebuild the
   * generated one from the current scalar range.  Resetting one function
   * leaves the other alone, whether it is generated or your own.
   *
   * These also serve as a way to re-derive the generated functions after the
   * input data changes, which the representation does not do on its own.
   */
  void ResetColorTransferFunction();
  void ResetScalarOpacity();
  void ResetTransferFunctions();
  ///@}

  ///@{
  /**
   * Whether the volume is lit.  For the rest of the shading parameters --
   * ambient, diffuse, specular, specular power, interpolation type -- use
   * GetVolumeProperty().
   */
  void SetShade(bool val);
  bool GetShade();
  ///@}

  ///@{
  /**
   * Conveniences that set the color array properties
   * (vtkScivisDataRepresentation::SetColorArrayName() and its siblings) in one
   * call.  A volume has no solid color: with no array named it draws the
   * data's active scalars.  It takes points, cells, and points then cells as
   * the association, and the component of a three-component array (or its
   * magnitude); field data is refused with a warning.
   *
   * The generated transfer functions span the range of the array being
   * rendered, so rendering a different array rebuilds whichever of them is not
   * yours, exactly as ResetTransferFunctions() would.
   */
  void ColorByPointArray(const char* arrayName);
  void ColorByCellArray(const char* arrayName);
  ///@}

  ///@{
  /**
   * The vtkScivisDataRepresentation contract.
   *
   * GetColorMap() reports the color transfer function, so a view labels this
   * volume's scalar bar with the colors actually on screen.  It is the same
   * object GetColorTransferFunction() returns; the two differ only in type, and
   * the typed one is the one to use when you want to add points to it.
   *
   * SetColorMap() takes a vtkColorTransferFunction and nothing else.  A volume
   * colors through a transfer function, so a map that is not one -- a lookup
   * table, say, which is what a view usually has to offer -- cannot be used and
   * is ignored rather than refused, since a view offers the same map to
   * everything drawing an array and expects to be turned down.  Passing a
   * transfer function here is the same as SetColorTransferFunction().
   */
  void SetColorMap(vtkScalarsToColors* map) override;
  void SetVisibility(bool val) override;
  bool GetVisibility() override;
  bool GetBounds(double bounds[6]) override;
  const char* GetRenderedArrayName() override;
  int GetRenderedFieldAssociation() override;
  bool GetDataRange(
    const char* arrayName, int fieldAssoc, double range[2], int component = -1) override;
  vtkScalarsToColors* GetColorMap() override;
  ///@}

  ///@{
  /**
   * The objects this representation is built from, for everything the API above
   * does not cover: ambient, diffuse, specular and interpolation type on the
   * property, blend mode and requested render mode on the mapper.
   *
   * Two things the representation holds them to, which reaching in will undo.
   * It tracks whether each transfer function is yours or one it generated, so
   * setting the property's color or scalar opacity directly leaves it believing
   * the function is still its own, and the next change of array will build over
   * what you set -- use SetColorTransferFunction() and SetScalarOpacity().  And
   * the mapper follows the clipping planes held by vtkScivisRepresentation, so
   * giving it a collection of its own disconnects AddClippingPlane().
   */
  vtkVolume* GetVolume();
  vtkVolumeProperty* GetVolumeProperty();
  vtkSmartVolumeMapper* GetVolumeMapper();
  ///@}

  ///@{
  /**
   * A volume mapper that draws in place of the built-in vtkSmartVolumeMapper:
   * one for data the built-in mapper cannot draw (a vtkExternalDataObject, such
   * as a Python data object whose Python mapper renders it), or on a backend it
   * does not support. It takes the representation's input, the clipping planes,
   * and before each render the array to draw (scalar mode and array name, as the
   * color array properties resolve them). The volume property's transfer
   * functions are the representation's as before. nullptr (the default) restores
   * the built-in mapper. Remove the representation from views that require a
   * delegate before clearing it.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  void SetMapperDelegate(vtkAbstractVolumeMapper* mapper);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_NOT_SUPPORTED)
  vtkAbstractVolumeMapper* GetMapperDelegate();
  ///@}

  /**
   * The actor that draws what is selected in the volume: the outer surface of the
   * selected cells as a wireframe (points for a point selection), red by default.
   * A volume is not drawn into the hardware selector's id buffers, so a surface pick
   * selects nothing in it; a frustum selection does, as do selections handed to
   * Select() in the input's ids.  For the highlight's look, use
   * GetSelectionActor()->GetProperty().  The highlight follows the input as it
   * changes.  An input the extraction cannot read (a vtkExternalDataObject) keeps the
   * selection without a highlight.
   */
  vtkActor* GetSelectionActor();

protected:
  vtkVolumeRepresentation();
  ~vtkVolumeRepresentation() override;

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

  bool AddToView(vtkScivisView* view) override;
  bool RemoveFromView(vtkScivisView* view) override;

  vtkSelection* ConvertSelection(vtkScivisView* view, vtkSelection* selection) override;
  void UpdateSelection(vtkSelection* selection, bool extend) override;

private:
  vtkVolumeRepresentation(const vtkVolumeRepresentation&) = delete;
  void operator=(const vtkVolumeRepresentation&) = delete;

  /**
   * Build the color and opacity functions the representation maintains from the
   * range of the array being rendered.  Leaves alone whichever function was set
   * from outside.
   */
  void CreateDefaultTransferFunctions();

  /**
   * The input, brought up to date.  Note that this must not update the
   * representation itself: it is also reached from RequestData().
   */
  vtkDataSet* GetInputDataSet();

  /**
   * The array being mapped to colors, and the attributes it comes from, as the
   * mapper resolves them from the data.
   */
  vtkDataArray* GetRenderedScalars(int& fieldAssoc);

  /**
   * Point the mapper at the array the color array properties name, and set
   * its vector mode for the component.  Returns a key for what is rendered,
   * so the default transfer functions are rebuilt when it changes.  Called
   * from RequestData().
   */
  std::string ApplyColorArray();

  /**
   * The input, brought up to date, if it is a vtkExternalDataObject.
   */
  vtkExternalDataObject* GetInputExternalData();

  /**
   * For an external input: the array the color array properties name, if its
   * summary lists one there, else its first array (name, association,
   * components); false if it lists none.
   */
  bool GetExternalRenderedArray(std::string& name, int& association, int& components);

  /**
   * ApplyColorArray() for an external input: the delegate is given the array.
   */
  std::string ApplyExternalColorArray();

  // What the default transfer functions were built for, and the last array
  // found missing (so it warns once).
  std::string RenderedColorArray;
  std::string MissingColorArray;

  vtkNew<vtkSmartVolumeMapper> VolumeMapper;
  vtkSmartPointer<vtkAbstractVolumeMapper> MapperDelegate;
  std::string ExternalRenderedArray;
  // Whether there is a mapper for the input; while there is none the volume is not
  // rendered, whatever visibility was asked for.
  bool Drawable = true;
  bool WantedVisibility = true;
  vtkNew<vtkVolume> Volume;
  vtkNew<vtkVolumeProperty> VolumeProperty;
  bool DefaultTransferFunctionsCreated;
  bool UserSetColorTransferFunction;
  bool UserSetScalarOpacity;

  /**
   * Build the highlight of a selection from the input, if either changed since it was
   * built, and show it if there is anything to highlight.
   */
  void UpdateSelectionGeometry(vtkSelection* selection);
  // The selection's highlight: extracted, its outer surface, drawn.
  bool HasSelectionGeometry = false;
  vtkNew<vtkExtractSelection> SelectionExtractor;
  vtkNew<vtkGeometryFilterDispatcher> SelectionGeometryFilter;
  vtkNew<vtkCompositePolyDataMapper> SelectionMapper;
  vtkNew<vtkActor> SelectionActor;
};

VTK_ABI_NAMESPACE_END
#endif
