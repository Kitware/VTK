// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @class   vtkPLYReader
 * @brief   read Stanford University PLY polygonal file format
 *
 * vtkPLYReader is a source object that reads polygonal data in
 * Stanford University PLY file format (see
 * http://graphics.stanford.edu/data/3Dscanrep). It requires that
 * the elements "vertex" and "face" are defined. The "vertex" element
 * must have the properties "x", "y", and "z". The "face" element must
 * have the property "vertex_indices" defined. Optionally, if the "face"
 * element has the properties "intensity" and/or the triplet "red",
 * "green", "blue", and optionally "alpha"; these are read and added as scalars
 * to the output data.
 * Additional scalar properties of the "vertex" element are read as point-data
 * arrays, preserving their numeric types. Custom list properties
 * (variable-length lists of values per vertex) are not read. Numbered
 * properties such as "scale_0" and "scale_1" are grouped according to
 * GroupNumberedProperties.
 * If the "face" element has the property "texcoord" a new TCoords
 * point array is created and points are duplicated if they have 2 or
 * more different texture coordinates. Points are duplicated only if
 * DuplicatePointsForFaceTexture is true (default).
 * This creates a polygonal data that can be textured without
 * artifacts. If unique points are required use a vtkCleanPolyData
 * filter after this reader or use this reader with DuplicatePointsForFaceTexture
 * set to false.
 *
 * This reader supports streaming.
 * Set `ReadFromInputStream` to true and set the `Stream` object to read from a stream.
 *
 * @sa
 * vtkPLYWriter, vtkCleanPolyData
 */

#ifndef vtkPLYReader_h
#define vtkPLYReader_h

#include "vtkAbstractPolyDataReader.h"
#include "vtkIOPLYModule.h"    // For export macro
#include "vtkResourceStream.h" // For vtkResourceStream

VTK_ABI_NAMESPACE_BEGIN
class vtkStringArray;

class VTKIOPLY_EXPORT vtkPLYReader : public vtkAbstractPolyDataReader
{
public:
  vtkTypeMacro(vtkPLYReader, vtkAbstractPolyDataReader);
  void PrintSelf(ostream& os, vtkIndent indent) override;

  /**
   * Construct object with merging set to true.
   */
  static vtkPLYReader* New();

  ///@{
  /**
   * Return true if, after a quick check of file header, it looks like the provided file or stream
   * can be read. Return false if it is sure it cannot be read. The stream version may move the
   * stream cursor. Only checks that the first line of the file is `ply`
   */
  static vtkTypeBool CanReadFile(VTK_FILEPATH const char* filename);
  static bool CanReadFile(vtkResourceStream* stream);
  ///@}

  vtkGetObjectMacro(Comments, vtkStringArray);

  ///@{
  /**
   * Group custom scalar vertex properties named "name_N", where N is a
   * nonnegative integer, into components of an array named "name".
   * Components are ordered by numeric suffix, even if suffixes are not
   * consecutive or start above zero. A numbered property is renamed even
   * without siblings: "field_1" alone becomes a single-component array
   * named "field". If the properties of a group have different numeric
   * types, or the group's name is already used, a warning is issued and
   * they are read as separate arrays. A property whose name is already
   * used is skipped with a warning. If false, each property is read as a
   * separate single-component array with its original name; set it to
   * false to keep the names of numbered properties. Defaults to true.
   */
  vtkSetMacro(GroupNumberedProperties, bool);
  vtkGetMacro(GroupNumberedProperties, bool);
  vtkBooleanMacro(GroupNumberedProperties, bool);
  ///@}

  /**
   * Tolerance used to detect different texture coordinates for shared
   * points for faces.
   */
  vtkGetMacro(FaceTextureTolerance, float);
  vtkSetMacro(FaceTextureTolerance, float);

  ///@{
  /**
   * Enable reading from an InputString instead of the default, a file.
   * Note that reading from an input stream would be more flexible (enabling
   * other kind of streams) and possibly more efficient because we don't need
   * to save the whole stream to a string. However a stream interface
   * does not translate well to python and the string interface satisfies
   * our current needs. So we leave the stream interface for future work.
   */
  vtkSetMacro(ReadFromInputString, bool);
  vtkGetMacro(ReadFromInputString, bool);
  vtkBooleanMacro(ReadFromInputString, bool);
  void SetInputString(const std::string& s) { this->InputString = s; }
  ///@}

  ///@{
  /**
   * Enable reading from an InputStream
   * `ReadFromInputStream` has an higher priority than `ReadFromInputString`.
   */
  vtkSetMacro(ReadFromInputStream, bool);
  vtkGetMacro(ReadFromInputStream, bool);
  vtkBooleanMacro(ReadFromInputStream, bool);
  ///@}

  /**
   * If true (default) and the "face" element has the property "texcoord" duplicate
   * face points if they have 2 or more different texture coordinates.
   * Otherwise, each texture coordinate for a face point overwrites previously set
   * texture coordinates for that point.
   */
  vtkGetMacro(DuplicatePointsForFaceTexture, bool);
  vtkSetMacro(DuplicatePointsForFaceTexture, bool);

protected:
  vtkPLYReader();
  ~vtkPLYReader() override;

  vtkStringArray* Comments;
  // Whether this object is reading from a string or a file.
  // Default is 0: read from file.
  bool ReadFromInputString;
  // The input string.
  std::string InputString;

  bool ReadFromInputStream = false;

  int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

private:
  vtkPLYReader(const vtkPLYReader&) = delete;
  void operator=(const vtkPLYReader&) = delete;

  float FaceTextureTolerance;
  bool DuplicatePointsForFaceTexture;
  bool GroupNumberedProperties = true;
};

VTK_ABI_NAMESPACE_END
#endif
