// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

/**
 * @class   vtkPointLabelRepresentation
 * @brief   Text at the points of a dataset, facing the viewer.
 *
 * vtkPointLabelRepresentation draws a label at each point of its input, in the
 * plane of the screen and at the point's place in the scene: the text follows the
 * point as the camera moves and always reads the right way round.  A label is the
 * value of a point array -- a string array as it is, numbers through a printf
 * format -- or, with no array named, the point's id:
 *
 * @code
 * vtkNew<vtkPointLabelRepresentation> labels;
 * labels->SetInputConnection(centers->GetOutputPort());
 * labels->SetLabelArrayName("name");
 * labels->SetFontSize(16);
 * view->AddRepresentation(labels);
 * @endcode
 *
 * @par Data, but not drawn data:
 * It has an input and follows the view's time like any other pipeline, but it
 * colors nothing by an array and frames nothing, so it derives from
 * vtkScivisRepresentation, as vtkTextOverlayRepresentation does: a view leaves it
 * out of scalar bars and camera resets.  Labels are drawn over opaque surfaces,
 * the ones at points behind them too; a translucent surface tints the labels
 * behind it.
 *
 * @sa vtkTextOverlayRepresentation vtkLabeledDataMapper
 */

#ifndef vtkPointLabelRepresentation_h
#define vtkPointLabelRepresentation_h

#include "vtkNew.h" // For ivar
#include "vtkScivisRepresentation.h"
#include "vtkViewsScivisModule.h" // For export macro
#include "vtkWrappingHints.h"     // For VTK_MARSHALAUTO

#include <string> // For ivar

VTK_ABI_NAMESPACE_BEGIN
class vtkActor2D;
class vtkDataSet;
class vtkLabeledDataMapper;
class vtkTextProperty;

class VTKVIEWSSCIVIS_EXPORT VTK_MARSHALAUTO vtkPointLabelRepresentation
  : public vtkScivisRepresentation
{
public:
  static vtkPointLabelRepresentation* New();
  vtkTypeMacro(vtkPointLabelRepresentation, vtkScivisRepresentation);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Whether the labels are drawn.  Default is on.
   */
  void SetVisibility(bool val) override;
  bool GetVisibility() override;
  ///@}

  ///@{
  /**
   * The point array whose values are the labels: a string array's strings, or a
   * numeric array's values through LabelFormat (every component, or
   * LabeledComponent's).  Empty, the default, labels each point with its id.
   */
  void SetLabelArrayName(const char* name);
  const char* GetLabelArrayName();
  ///@}

  ///@{
  /**
   * The printf format of numeric labels, such as "%.2f".  Empty, the default, is
   * %g for floating point and %d for integers, characters included.
   */
  void SetLabelFormat(const char* format);
  const char* GetLabelFormat();
  ///@}

  ///@{
  /**
   * The one component of a numeric array's tuples to label, or -1 (the default)
   * for all of them.
   */
  void SetLabeledComponent(int component);
  int GetLabeledComponent();
  ///@}

  ///@{
  /**
   * How the labels are drawn.  Each label is centered on its point by default.
   * For anything else, use GetTextProperty() directly.
   */
  void SetFontSize(int size);
  int GetFontSize();
  void SetColor(double r, double g, double b);
  double* GetColor() VTK_SIZEHINT(3);
  void SetBold(bool bold);
  bool GetBold();
  ///@}

  /**
   * How the labels are drawn: font, size, color, opacity, frame, justification.
   */
  vtkTextProperty* GetTextProperty();

protected:
  vtkPointLabelRepresentation();
  ~vtkPointLabelRepresentation() override;

  int FillInputPortInformation(int port, vtkInformation* info) override;
  int RequestData(vtkInformation* request, vtkInformationVector** inputVector,
    vtkInformationVector* outputVector) override;

  bool AddToView(vtkScivisView* view) override;
  bool RemoveFromView(vtkScivisView* view) override;

private:
  vtkPointLabelRepresentation(const vtkPointLabelRepresentation&) = delete;
  void operator=(const vtkPointLabelRepresentation&) = delete;

  void ApplyLabelMode();
  void ApplyLabelFormat(vtkDataSet* input);

  std::string LabelArrayName;
  std::string LabelFormat;
  vtkNew<vtkLabeledDataMapper> Mapper;
  vtkNew<vtkActor2D> Actor;
};

VTK_ABI_NAMESPACE_END
#endif
