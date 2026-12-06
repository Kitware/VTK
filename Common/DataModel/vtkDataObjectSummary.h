// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkDataObjectSummary
 * @brief   what an application needs to know of a data object it cannot see into
 *
 * vtkDataObjectSummary describes a data object in a few values: a kind (a name
 * its owner chooses, such as "mylibrary.octree"), bounds, a count of elements per
 * attribute association, and the arrays a user can choose (name, association,
 * components, type, and a value range where one is known). It is what a
 * vtkExternalDataObject gives through Describe(), and what array menus, color
 * maps and camera resets need.
 *
 * Summaries of the pieces of one data set, on one process or on several, merge:
 * bounds are unioned, counts summed, arrays matched by name and association
 * (the larger number of components kept), and their ranges unioned (Merge()).
 *
 * @sa
 * vtkExternalDataObject
 */

#ifndef vtkDataObjectSummary_h
#define vtkDataObjectSummary_h

#include "vtkCommonDataModelModule.h" // For export macro
#include "vtkObject.h"

#include <memory> // For the internals

VTK_ABI_NAMESPACE_BEGIN
class VTKCOMMONDATAMODEL_EXPORT vtkDataObjectSummary : public vtkObject
{
public:
  static vtkDataObjectSummary* New();
  vtkTypeMacro(vtkDataObjectSummary, vtkObject);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Forget everything: no kind, no bounds, no counts, no arrays.
   */
  void Initialize();

  ///@{
  /**
   * The kind of data, a name its owner chooses ("mylibrary.octree").
   */
  vtkSetStringMacro(Kind);
  vtkGetStringMacro(Kind);
  ///@}

  ///@{
  /**
   * The bounds (xmin, xmax, ymin, ymax, zmin, zmax). Uninitialized
   * (vtkMath::UninitializeBounds) until set; HasBounds() says which.
   */
  void SetBounds(const double bounds[6]);
  void SetBounds(double xmin, double xmax, double ymin, double ymax, double zmin, double zmax);
  void GetBounds(double bounds[6]);
  bool HasBounds();
  ///@}

  ///@{
  /**
   * The number of elements of an attribute association (vtkDataObject's
   * FieldAssociations: points, cells, ...): -1 for one not set.
   */
  void SetNumberOfElements(int association, vtkIdType count);
  vtkIdType GetNumberOfElements(int association);
  ///@}

  ///@{
  /**
   * The arrays. AddArray gives the new array's index; adding one of a name and
   * association already present replaces its description and forgets its range.
   */
  int AddArray(const char* name, int association, int numberOfComponents, int dataType);
  int GetNumberOfArrays();
  const char* GetArrayName(int index);
  int GetArrayAssociation(int index);
  int GetArrayNumberOfComponents(int index);
  int GetArrayDataType(int index);
  int FindArray(const char* name, int association);
  ///@}

  ///@{
  /**
   * An array's range of values, of a component or (component -1) of the
   * magnitude. GetArrayRange gives false where none is known.
   */
  void SetArrayRange(int index, int component, double minimum, double maximum);
  bool GetArrayRange(int index, int component, double range[2]);
  ///@}

  /**
   * Add another piece's summary to this one: bounds unioned, counts summed,
   * arrays matched by name and association (added where missing, the larger
   * number of components kept, the data type left as this summary's), ranges
   * unioned. An unset kind takes the other's; two kinds that differ make it
   * empty.
   */
  void Merge(vtkDataObjectSummary* other);

protected:
  vtkDataObjectSummary();
  ~vtkDataObjectSummary() override;

private:
  vtkDataObjectSummary(const vtkDataObjectSummary&) = delete;
  void operator=(const vtkDataObjectSummary&) = delete;

  char* Kind = nullptr;
  struct vtkInternals;
  std::unique_ptr<vtkInternals> Internals;
};

VTK_ABI_NAMESPACE_END
#endif
