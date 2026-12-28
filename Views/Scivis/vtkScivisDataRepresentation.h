// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkScivisDataRepresentation
 * @brief   A representation of data, and the contract a view reads it through.
 *
 * vtkScivisDataRepresentation is a vtkScivisRepresentation with data behind it:
 * an input to draw, a selection that can be made in it, and colors that come
 * from an array.  Everything a view does across representations -- sharing a
 * color map between two of them, labelling a scalar bar with a merged range,
 * framing the camera on the whole scene -- is built out of the questions
 * declared here.
 *
 * They are all required.  A representation that draws data can answer every one
 * of them, and one that cannot is an annotation, which derives from
 * vtkScivisRepresentation instead and is never asked.
 *
 * @sa vtkScivisRepresentation vtkScivisView vtkSurfaceRepresentation
 * vtkVolumeRepresentation
 */

#ifndef vtkScivisDataRepresentation_h
#define vtkScivisDataRepresentation_h

#include "vtkNew.h" // For ivars
#include "vtkScivisRepresentation.h"
#include "vtkSmartPointer.h"      // For ivars
#include "vtkViewsScivisModule.h" // For export macro
#include "vtkWrappingHints.h"     // For VTK_MARSHALAUTO

VTK_ABI_NAMESPACE_BEGIN
class vtkAlgorithmOutput;
class vtkPlane;
class vtkPlaneCollection;
class vtkScalarsToColors;
class vtkScivisView;
class vtkSelection;

class VTKVIEWSSCIVIS_EXPORT VTK_MARSHALAUTO vtkScivisDataRepresentation
  : public vtkScivisRepresentation
{
public:
  vtkTypeMacro(vtkScivisDataRepresentation, vtkScivisRepresentation);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * The extent of what this representation draws, in world coordinates, as
   * (xmin, xmax, ymin, ymax, zmin, zmax).
   *
   * Returns false and leaves @a bounds untouched when there is no extent to
   * report -- a representation drawn in screen space, or one whose input has
   * not arrived yet.
   */
  virtual bool GetBounds(double bounds[6]) = 0;

  ///@{
  /**
   * The array being mapped to colors, and one of the
   * vtkDataObject::FIELD_ASSOCIATION_* values for the attributes it comes from.
   *
   * Report what is actually being drawn rather than what was asked for.  A
   * representation that was told to color by an array reports that array; one
   * that was told nothing reports whatever it falls back to, which is usually
   * the active scalars.  A scalar bar has to be labelled with what is on
   * screen, so reporting the fallback is what makes the common case -- data
   * straight out of a reader, no array ever selected -- come out with a bar.
   *
   * The association means nothing while the name is null, which is what a
   * representation reports when it has nothing to color by yet.
   */
  virtual const char* GetRenderedArrayName() = 0;
  virtual int GetRenderedFieldAssociation() = 0;
  ///@}

  ///@{
  /**
   * What this representation colors by: an array's name, where to look for
   * it, and which of its components to map.
   *
   * - ColorArrayName: the array.  Empty (the default) draws a solid color --
   *   except on a volume, which has no solid color and draws its data's active
   *   scalars instead.
   * - ColorArrayAssociation: one of the vtkDataObject::FIELD_ASSOCIATION_*
   *   values.  FIELD_ASSOCIATION_POINTS_THEN_CELLS (the default) looks in the
   *   point data and then in the cell data, so a name alone is enough unless
   *   both have an array of that name.  FIELD_ASSOCIATION_POINTS and
   *   FIELD_ASSOCIATION_CELLS look in one place; FIELD_ASSOCIATION_NONE takes
   *   the array from the field data (surfaces only).  Other associations are
   *   refused with a warning.
   * - ColorArrayComponent: the component of a multi-component array to map,
   *   or -1 (the default) for its magnitude.
   *
   * Each setter only records its value; the representation works out what to
   * draw from the three when it next updates, so they can be set in any
   * order, one at a time, and before the data exists.  An array the data does
   * not have is not an error when set: the representation draws as if no
   * array were named, and warns, until the data has it.
   *
   * The getters report what was set.  What is being drawn after resolution
   * is GetRenderedArrayName() and GetRenderedFieldAssociation().
   */
  vtkSetStringMacro(ColorArrayName);
  vtkGetStringMacro(ColorArrayName);
  void SetColorArrayAssociation(int association);
  vtkGetMacro(ColorArrayAssociation, int);
  void SetColorArrayAssociationToPoints();
  void SetColorArrayAssociationToCells();
  void SetColorArrayAssociationToNone();
  void SetColorArrayAssociationToPointsThenCells();
  vtkSetClampMacro(ColorArrayComponent, int, -1, VTK_INT_MAX);
  vtkGetMacro(ColorArrayComponent, int);
  ///@}

  /**
   * The range of @a arrayName over the data this representation draws, so that
   * several representations of one array can be given a range that covers all
   * of them.  @a fieldAssoc is one of the vtkDataObject::FIELD_ASSOCIATION_*
   * values, and @a component selects a component of a multi-component array,
   * -1 asking for the magnitude.
   *
   * Report over the input rather than over whatever geometry is extracted from
   * it, so that two representations drawing the same array agree on its range
   * even when one of them only draws a surface of it.
   *
   * Returns false and leaves @a range untouched when the array is not there.
   */
  virtual bool GetDataRange(
    const char* arrayName, int fieldAssoc, double range[2], int component = -1) = 0;

  ///@{
  /**
   * The color map this representation draws through.
   *
   * SetColorMap() is an offer, not an instruction.  A view hands the same map
   * to every representation drawing the same array, so that they come out the
   * same color; a representation that owns transfer functions of its own is
   * free to ignore it.  Whatever GetColorMap() reports afterwards is what the
   * view labels its scalar bar with, and a view sets a range only on a map that
   * was taken up -- so ignoring the offer leaves both your colors and your
   * range alone.
   *
   * That makes this the wrong place for an application to choose a color map:
   * the view offers again on every render, and a map set here is replaced by
   * the one the view shares for the array.  To choose the map an array is drawn
   * through, register it with the view's vtkLookupTableManager, which is where
   * a view takes what it offers from:
   *
   * @code
   * view->GetLookupTableManager()->SetLookupTable("Temperature", myMap);
   * @endcode
   *
   * Every representation drawing that array is then handed your map, its scalar
   * bar shows it, and the range you gave it is kept rather than spanned over
   * the data.
   */
  virtual void SetColorMap(vtkScalarsToColors* map) = 0;
  virtual vtkScalarsToColors* GetColorMap() = 0;
  ///@}

  ///@{
  /**
   * Planes that cut away part of what this representation draws.  Anything on
   * the negative side of a plane is not drawn; up to six planes apply at once.
   *
   * This is the one piece of the contract implemented here rather than left to
   * subclasses, because every mapper carries the same clipping and there is
   * nothing to be gained by each representation forwarding six methods of its
   * own.  A subclass hands GetClippingPlanes() to its mapper once, and the
   * mapper follows the collection from then on.  A representation drawn in
   * screen space simply never consults them.
   *
   * SetClippingPlanes() copies the planes into the collection this
   * representation owns rather than adopting the collection itself, so the
   * collection a subclass wired up stays the one in use.  Mutating the
   * collection returned by GetClippingPlanes() works and takes effect on the
   * next render.
   */
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  void AddClippingPlane(vtkPlane* plane);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  void RemoveClippingPlane(vtkPlane* plane);
  VTK_MARSHALEXCLUDE(VTK_MARSHAL_EXCLUDE_REASON_IS_INTERNAL)
  void RemoveAllClippingPlanes();
  void SetClippingPlanes(vtkPlaneCollection* planes);
  vtkPlaneCollection* GetClippingPlanes();
  int GetNumberOfClippingPlanes();
  ///@}

  /**
   * A shallow copy of an input, kept up to date, that the filters inside a
   * representation can be connected to without holding its own pipeline open.
   */
  vtkAlgorithmOutput* GetInternalOutputPort() { return this->GetInternalOutputPort(0); }
  vtkAlgorithmOutput* GetInternalOutputPort(int port)
  {
    return this->GetInternalOutputPort(port, 0);
  }
  virtual vtkAlgorithmOutput* GetInternalOutputPort(int port, int conn);

  ///@{
  /**
   * Whether a view may select in this representation at all.  Default is on.
   */
  vtkSetMacro(Selectable, bool);
  vtkGetMacro(Selectable, bool);
  vtkBooleanMacro(Selectable, bool);
  ///@}

  /**
   * Hand this representation a selection made in @a view.  It is converted into
   * this representation's own terms and becomes the current one; @a extend adds
   * to what is already selected rather than replacing it.  Subclasses override
   * ConvertSelection() rather than this.
   */
  void Select(vtkScivisView* view, vtkSelection* selection)
  {
    this->Select(view, selection, false);
  }
  void Select(vtkScivisView* view, vtkSelection* selection, bool extend);

  /**
   * What this representation currently has selected, or null.
   */
  vtkSelection* GetCurrentSelection();

  ///@{
  /**
   * The time this representation asks its input for.
   *
   * While set, every update requests UPDATE_TIME_STEP from the input, so a
   * temporal pipeline produces that time.  A view sets this from its own time
   * (vtkScivisView::SetViewTime()) before updating, which keeps everything it
   * shows at one time; there is no need to call it directly when the
   * representation is in a view.  ResetUpdateTime() stops asking; the input
   * keeps the time it has until it next executes for another reason.
   *
   * Changing the time only marks this representation modified when its input
   * reports time (TIME_STEPS or TIME_RANGE): data that does not change over
   * time is not re-executed.
   */
  void SetUpdateTime(double time);
  double GetUpdateTime() { return this->UpdateTime; }
  bool GetUpdateTimeValid() { return this->UpdateTimeValid; }
  void ResetUpdateTime();
  ///@}

  /**
   * Whether the input reports time (TIME_STEPS or TIME_RANGE) as of its last
   * information pass.
   */
  bool HasTemporalInput();

protected:
  vtkScivisDataRepresentation();
  ~vtkScivisDataRepresentation() override;

  ///@{
  /**
   * Ask the input for the update time, when one is set.
   */
  int RequestUpdateExtent(vtkInformation* request, vtkInformationVector** inputVector,
    vtkInformationVector* outputVector) override;
  int RequestUpdateTime(vtkInformation* request, vtkInformationVector** inputVector,
    vtkInformationVector* outputVector) override;
  ///@}

  /**
   * Turn a selection made in @a view into one expressed over this
   * representation's own input.  The default returns it unchanged; return null
   * to reject it.
   */
  virtual vtkSelection* ConvertSelection(vtkScivisView* view, vtkSelection* selection);

  /**
   * Make @a selection current and fire SelectionChangedEvent.
   */
  virtual void UpdateSelection(vtkSelection* selection, bool extend);

  vtkNew<vtkPlaneCollection> ClippingPlanes;
  vtkSmartPointer<vtkSelection> CurrentSelection;
  bool Selectable;
  double UpdateTime = 0.0;
  bool UpdateTimeValid = false;
  char* ColorArrayName = nullptr;
  int ColorArrayAssociation;
  int ColorArrayComponent = -1;

private:
  friend class vtkScivisView;

  vtkScivisDataRepresentation(const vtkScivisDataRepresentation&) = delete;
  void operator=(const vtkScivisDataRepresentation&) = delete;

  class Internals;
  Internals* Implementation;
};

VTK_ABI_NAMESPACE_END
#endif
