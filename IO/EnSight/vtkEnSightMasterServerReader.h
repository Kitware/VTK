// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkEnSightMasterServerReader
 * @brief   reader for compound EnSight files
 *
 * @deprecated in VTK 9.8: use vtkEnSightSOSGoldReader.
 */

#ifndef vtkEnSightMasterServerReader_h
#define vtkEnSightMasterServerReader_h

#include "vtkDeprecation.h" // For VTK_DEPRECATED_IN_9_8_0
#include "vtkGenericEnSightReader.h"
#include "vtkIOEnSightModule.h" // For export macro

VTK_ABI_NAMESPACE_BEGIN
class vtkCollection;

class VTK_DEPRECATED_IN_9_8_0(
  "Use vtkEnSightSOSGoldReader") VTKIOENSIGHT_EXPORT vtkEnSightMasterServerReader
  : public vtkGenericEnSightReader
{
public:
  vtkTypeMacro(vtkEnSightMasterServerReader, vtkGenericEnSightReader);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  static vtkEnSightMasterServerReader* New();

  /**
   * Determine which file should be read for piece
   */
  int DetermineFileName(int piece);

  ///@{
  /**
   * Get the file name that will be read.
   */
  vtkGetFilePathMacro(PieceCaseFileName);
  ///@}

  ///@{
  /**
   * Set or get the current piece.
   */
  vtkSetMacro(CurrentPiece, int);
  vtkGetMacro(CurrentPiece, int);
  ///@}

  int CanReadFile(VTK_FILEPATH const char* fname) override;

protected:
  vtkEnSightMasterServerReader();
  ~vtkEnSightMasterServerReader() override;

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;
  int RequestInformation(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

  vtkSetFilePathMacro(PieceCaseFileName);
  char* PieceCaseFileName;
  int MaxNumberOfPieces;
  int CurrentPiece;

private:
  vtkEnSightMasterServerReader(const vtkEnSightMasterServerReader&) = delete;
  void operator=(const vtkEnSightMasterServerReader&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
