// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkSPZReader
 * @brief read gzip-compressed SPZ Gaussian splatting files
 *
 * Supports SPZ versions 2 and 3 and spherical harmonic degrees zero through
 * three. The output is vtkPolyData with the following arrays:
 * - Points: three-component float positions.
 * - "scale": three-component float decoded Gaussian axis scales.
 * - "rotation": four-component float quaternions in WXYZ order.
 * - "color": active unsigned-char RGBA scalars containing decoded colors and
 *   opacity in the alpha channel.
 *
 * Higher-order spherical harmonic (SH) coefficients are unsigned-char point
 * arrays, included up to the SH degree stored in the file:
 * - Degree 1: "sh_degree_1", 9 components (3 RGB coefficients).
 * - Degree 2: "sh_degree_2", 15 components (5 RGB coefficients).
 * - Degree 3: "sh_degree_3", 21 components (7 RGB coefficients).
 * Each tuple contains consecutive RGB coefficients in increasing spherical
 * harmonic order m. For degree l, m ranges from -l to +l, identifying the
 * 2*l + 1 directional basis functions within that degree. For degree 1, the
 * tuple stores RGB for m=-1, then RGB for m=0, then RGB for m=+1.
 * Each byte b encodes the coefficient (b - 128) / 128, so 128 is zero and
 * the range is [-1, 127/128].
 *
 * With vtkOpenGLPointGaussianMapper, enable UseKnownArrays to select these
 * arrays automatically. For manual selection with vtkPointGaussianMapper, use
 * AnisotropicOn(), SetScaleArray("scale"), SetRotationArray("rotation"), and
 * direct point colors. Select optional SH arrays with SetSHDegree1Array(),
 * SetSHDegree2Array(), and SetSHDegree3Array() on vtkPointGaussianMapper.
 * No vertex cells are generated. A seekable Stream takes precedence over
 * FileName. Compressed data and the decoded payload are read into memory.
 *
 * @sa vtkSplatReader vtkPointGaussianMapper
 */

#ifndef vtkSPZReader_h
#define vtkSPZReader_h

#include "vtkAbstractPolyDataReader.h"
#include "vtkIOGaussianSplattingModule.h" // For export macro

VTK_ABI_NAMESPACE_BEGIN
class vtkResourceStream;

class VTKIOGAUSSIANSPLATTING_EXPORT vtkSPZReader : public vtkAbstractPolyDataReader
{
public:
  static vtkSPZReader* New();
  vtkTypeMacro(vtkSPZReader, vtkAbstractPolyDataReader);

  ///@{
  /**
   * Probe a file or seekable stream for gzip data that starts with an SPZ header
   * of a supported version, without changing the stream position. Update()
   * validates the rest of the header and the payload. Files that cannot be
   * opened, null arguments, and non-seekable streams return false.
   */
  static bool CanReadFile(VTK_FILEPATH const char* filename);
  static bool CanReadFile(vtkResourceStream* stream);
  ///@}

protected:
  vtkSPZReader() = default;
  ~vtkSPZReader() override = default;

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

private:
  vtkSPZReader(const vtkSPZReader&) = delete;
  void operator=(const vtkSPZReader&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
