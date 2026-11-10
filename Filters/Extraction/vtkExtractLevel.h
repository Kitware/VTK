// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkExtractLevel
 * @brief   extract levels between min and max from a
 * hierarchical box dataset.
 *
 * vtkExtractLevel filter extracts the levels between (and including) the user
 * specified min and max levels.
 *
 * @deprecated in VTK 9.8: use vtkExtractBlockUsingDataAssembly with one
 * "/Root/LevelN" selector per level, which outputs a
 * vtkPartitionedDataSetCollection with one partitioned dataset per level.
 */

#ifndef vtkExtractLevel_h
#define vtkExtractLevel_h

#include "vtkDeprecation.h"             // For VTK_DEPRECATED_IN_9_8_0
#include "vtkFiltersExtractionModule.h" // For export macro
#include "vtkMultiBlockDataSetAlgorithm.h"

VTK_ABI_NAMESPACE_BEGIN
class VTK_DEPRECATED_IN_9_8_0("Use vtkExtractBlockUsingDataAssembly with /Root/LevelN selectors")
  VTKFILTERSEXTRACTION_EXPORT vtkExtractLevel : public vtkMultiBlockDataSetAlgorithm
{
public:
  static vtkExtractLevel* New();
  vtkTypeMacro(vtkExtractLevel, vtkMultiBlockDataSetAlgorithm);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  ///@{
  /**
   * Select the levels that should be extracted. All other levels will have no
   * datasets in them.
   */
  void AddLevel(unsigned int level);
  void RemoveLevel(unsigned int level);
  void RemoveAllLevels();
  ///@}

protected:
  vtkExtractLevel();
  ~vtkExtractLevel() override;

  int RequestUpdateExtent(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

  /// Implementation of the algorithm.
  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

  int FillInputPortInformation(int port, vtkInformation* info) override;
  int FillOutputPortInformation(int port, vtkInformation* info) override;

private:
  vtkExtractLevel(const vtkExtractLevel&) = delete;
  void operator=(const vtkExtractLevel&) = delete;

  class vtkSet;
  vtkSet* Levels;
};

VTK_ABI_NAMESPACE_END
#endif
