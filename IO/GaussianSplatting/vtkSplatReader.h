// SPDX-FileCopyrightText: Copyright (c) 2019-2021 Kitware SAS
// SPDX-FileCopyrightText: Copyright (c) 2021-2025 Michael Migliore, Mathieu Westphal
// SPDX-FileCopyrightText: Copyright (c) 2025 F3D-APP Foundation
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class vtkSplatReader
 * @brief read binary SPLAT Gaussian splatting files
 *
 * Reads the 32-byte, little-endian records used by antimatter15/splat.
 * Each record contains a center, three linear scales, RGBA color, and a
 * quantized WXYZ quaternion. The output is vtkPolyData with the following arrays:
 * - Points: three-component float positions.
 * - "scale": three-component float Gaussian axis scales.
 * - "rotation": four-component float decoded quaternions in WXYZ order.
 * - "color": active unsigned-char RGBA scalars, with opacity in the alpha channel.
 *
 * This format does not contain spherical harmonic coefficients or an identifying
 * file signature.
 *
 * With vtkOpenGLPointGaussianMapper, enable UseKnownArrays to select these
 * arrays automatically. For manual selection with vtkPointGaussianMapper, use
 * AnisotropicOn(), SetScaleArray("scale"), SetRotationArray("rotation"), and
 * direct point colors.
 * No vertex cells are generated. A seekable Stream takes precedence over
 * FileName. Empty files and incomplete records are rejected. Records with a
 * non-finite position or a non-finite or non-positive scale are kept as read,
 * and the reader warns with their count.
 *
 * @sa vtkSPZReader vtkPointGaussianMapper
 */

#ifndef vtkSplatReader_h
#define vtkSplatReader_h

#include "vtkAbstractPolyDataReader.h"
#include "vtkIOGaussianSplattingModule.h" // For export macro

VTK_ABI_NAMESPACE_BEGIN
class vtkResourceStream;

class VTKIOGAUSSIANSPLATTING_EXPORT vtkSplatReader : public vtkAbstractPolyDataReader
{
public:
  static vtkSplatReader* New();
  vtkTypeMacro(vtkSplatReader, vtkAbstractPolyDataReader);

  ///@{
  /**
   * Probe a file or seekable stream without changing the stream position. Check
   * that its size is a nonzero multiple of 32 bytes and its first record has
   * finite positions and positive finite scales. The format has no signature, so
   * this is only a heuristic. Files that cannot be opened, null arguments, and
   * non-seekable streams return false.
   */
  static bool CanReadFile(VTK_FILEPATH const char* filename);
  static bool CanReadFile(vtkResourceStream* stream);
  ///@}

protected:
  vtkSplatReader();
  ~vtkSplatReader() override = default;

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

private:
  vtkSplatReader(const vtkSplatReader&) = delete;
  void operator=(const vtkSplatReader&) = delete;
};

VTK_ABI_NAMESPACE_END
#endif
