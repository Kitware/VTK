// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
/**
 * @namespace vtkHDFUtilities
 * @brief Common utility variables and functions for reader and writer of vtkHDF
 *
 */

#ifndef vtkHDFUtilities_h
#define vtkHDFUtilities_h

#include "vtkDataArray.h"
#include "vtkDataObject.h"
#include "vtkDeprecation.h" // For VTK_DEPRECATED_IN_9_7_0
#include "vtkHDF5ScopedHandle.h"
#include "vtkIOHDFModule.h" // For export macro
#include "vtkStringArray.h"
#include "vtkType.h"
#include "vtk_hdf5.h"

#include <array>
#include <string>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN

#if VTK_ID_TYPE_IMPL == VTK_LONG_LONG
#define VTK_ID_H5T H5T_NATIVE_LLONG
#elif VTK_ID_TYPE_IMPL == VTK_LONG
#define VTK_ID_H5T H5T_NATIVE_LONG
#elif VTK_ID_TYPE_IMPL == VTK_INT
#define VTK_ID_H5T H5T_NATIVE_INT
#else
#error "No HDF5 type available for vtkIdType"
#endif

class vtkMemoryResourceStream;

namespace vtkHDFUtilities
{
const std::string VTKHDF_ROOT_PATH = "/VTKHDF";

/*
 * The number of PolyData topologies saved in vtkHDF format
 */
constexpr std::size_t NUM_POLY_DATA_TOPOS = 4;

/*
 * A vector of the topology names that are saved in vtkHDF
 * Can be used for the name of the HDF group only
 */
const std::vector<std::string> POLY_DATA_TOPOS{ "Vertices", "Lines", "Polygons", "Strips" };

/*
 * Attribute tag used in the cache storage to indicate arrays related to the geometry of the data
 * set and not fields of the data set
 */
constexpr int GEOMETRY_ATTRIBUTE_TAG = -42;

/*
 * How many attribute types we have. This returns 3: point, cell and field
 * attribute types.
 */
VTKIOHDF_EXPORT std::vector<int> GetAttributeTypes();

/**
 * Read the dataset type string for the given group,
 * and return the index of the type as defined in vtkType.h
 * Return false if not found or on error.
 */
VTKIOHDF_EXPORT bool ReadDataSetType(hid_t groupID, int& dataSetType);

/*
 * Make sure we replace any illegal characters in the objectName (slash, dot) by an underscore, as
 * they would create a HDF5 subgroup.
 */
VTKIOHDF_EXPORT void MakeObjectNameValid(std::string& objectName);

/*
 * Returns the id to a HDF datatype (H5T) from a VTK datatype
 * Returns H5I_INVALID_HID if no corresponding type is found
 */
VTKIOHDF_EXPORT hid_t getH5TypeFromVtkType(int dataType);

/**
 * Return true if the given path exists
 */
VTKIOHDF_EXPORT bool PathExists(hid_t group, const std::string& path);

/**
 * Read one integer metadata value at row/col. Use column >= 0 for a two-dimensional dataset.
 */
VTKIOHDF_EXPORT bool ReadMetadataValue(
  hid_t group, const std::string& path, hsize_t row, vtkIdType& value, int column = -1);

/**
 * Create a variable-length string datatype
 */
VTKIOHDF_EXPORT vtkHDF::ScopedH5THandle CreateVariableLengthStringType();

/*
 * @struct TemporalGeometryOffsets
 * @brief Use to get the offsets for temporal vtkHDF.
 *
 * To use it, create an object using the templated constructor of this struct.
 * It will fill the object with data that can be then retrieved.
 */
struct VTKIOHDF_EXPORT TemporalGeometryOffsets
{
public:
  TemporalGeometryOffsets();

  vtkIdType PartOffset = 0;
  vtkIdType PointOffset = 0;
  std::vector<vtkIdType> CellOffsets;
  std::vector<vtkIdType> ConnectivityOffsets;

  // Polyhedron
  vtkIdType FaceConnectivityOffset = 0;
  vtkIdType PolyhedronToFaceIdOffset = 0;
  vtkIdType FaceOffset = 0;
  bool HasPolyhedron = false;

  template <class T>
  bool GetOffsets(T* impl, vtkIdType step);
};

/*
 * Offsets for temporalHyperTreeGrid
 */
struct VTKIOHDF_EXPORT TemporalHyperTreeGridOffsets
{
public:
  bool Success = true;
  vtkIdType TreeIdsOffset = 0;
  vtkIdType DepthPerTreeOffset = 0;
  vtkIdType NumberOfCellsPerTreeDepthOffset = 0;
  vtkIdType DescriptorsOffset = 0;
  vtkIdType MaskOffset = 0;
  vtkIdType XCoordinatesOffset = 0;
  vtkIdType YCoordinatesOffset = 0;
  vtkIdType ZCoordinatesOffset = 0;
  vtkIdType PartOffset = 0;

  template <class T>
  TemporalHyperTreeGridOffsets(T* impl, vtkIdType step);
};

/**
 * Open a VTK HDF file and checks if it is valid.
 * Set quiet to true to avoid displaying errors.
 * On success, fileID is set to a valid hid and the function returns true
 */
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the version with quiet arg.")
VTKIOHDF_EXPORT bool Open(const char* fileName, hid_t& fileID);

/**
 * Open a VTK HDF file and checks if it is valid.
 * On success, fileID is set to a valid hid and the function returns true
 */
VTKIOHDF_EXPORT bool Open(const char* fileName, hid_t& fileID, bool quiet);

/**
 * Open a VTK HDF file image from memory and checks if it is valid.
 * Set quiet to true to avoid displaying errors.
 * On success, fileImageID is set to a valid hid and the function returns true
 */
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the version with quiet arg.")
VTKIOHDF_EXPORT bool Open(vtkMemoryResourceStream* stream, hid_t& fileImageID);

/**
 * Open a VTK HDF file image from memory and checks if it is valid.
 * Set quiet to true to avoid displaying errors.
 * On success, fileImageID is set to a valid hid and the function returns true
 */
VTKIOHDF_EXPORT bool Open(vtkMemoryResourceStream* stream, hid_t& fileImageID, bool quiet);

/**
 * Convert C++ template type T to HDF5 native type
 * this can be constexpr in C++17 standard
 */
template <typename T>
VTKIOHDF_EXPORT hid_t TemplateTypeToHdfNativeType();

/**
 * Reads an attribute from the group passed to it
 */
template <typename T>
VTKIOHDF_EXPORT bool GetAttribute(
  hid_t group, const char* attributeName, size_t numberOfElements, T* value);

/**
 * Get string argument, variable or fixed size
 */
VTKIOHDF_EXPORT bool GetStringAttribute(
  hid_t groupID, const std::string& name, std::string& attribute);

/**
 * Read the number of steps of an HDF group
 */
VTKIOHDF_EXPORT std::size_t GetNumberOfSteps(hid_t groupID);

/**
 * Returns the dimensions of a HDF dataset of a file.
 */
VTKIOHDF_EXPORT std::vector<hsize_t> GetDimensions(hid_t fileID, const char* datasetName);

/**
 * Return the dimensions of an open dataset.
 */
VTKIOHDF_EXPORT std::vector<hsize_t> GetDimensions(hid_t dataset);

/**
 * Initialize meta information of the file.
 */

///@{
/**
 * Retrieve HDF information from provided rootId, rootName and groupPrefix
 *
 * @arg rootID The root to use to open a dataset from
 * @arg rootName The path to open from the rootId
 * @arg groupPrefix Prefix to add in front of the groupName like "Level0/" to access
 * "Level0/FieldData"
 * @arg groupId Set to the resulting id of the group being opened
 * @arg version Set to the version of the file being opened
 * @arg dataSetType Set to the type of the dataset being opened
 * @arg numberOfPieces Set to the number of pieces in the dataset being opened
 * @arg attributeDataGroup map POINT/CELL/FIELD/ROW to HDF5 data groups
 * @return true on sucess, false otherwise
 */
VTKIOHDF_EXPORT bool RetrieveHDFInformation(hid_t& rootID, const std::string& rootName,
  const std::string& groupPrefix, hid_t& groupID, std::array<int, 2>& version, int& dataSetType,
  int& numberOfPieces, std::map<int, hid_t>& attributeDataGroup);
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the groupPrefix version instead.")
VTKIOHDF_EXPORT bool RetrieveHDFInformation(hid_t& fileID, hid_t& groupID,
  const std::string& rootName, std::array<int, 2>& version, int& dataSetType, int& numberOfPieces,
  std::array<hid_t, 3>& attributeDataGroup);
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the std::map version instead.")
VTKIOHDF_EXPORT bool RetrieveHDFInformation(hid_t& rootID, const std::string& rootName,
  const std::string& groupPrefix, hid_t& groupID, std::array<int, 2>& version, int& dataSetType,
  int& numberOfPieces, std::array<hid_t, 3>& attributeDataGroup);
///@}

/**
 * Convenient callback method to retrieve a name when calling a H5Giterate()
 */
VTKIOHDF_EXPORT herr_t FileInfoCallBack(
  hid_t loc_id, const char* name, const H5L_info_t* info, void* opdata);

///@{
/**
 * Returns the names of arrays for 'attributeType' (point or cell).
 */
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the std::map version instead.")
VTKIOHDF_EXPORT std::vector<std::string> GetArrayNames(
  const std::array<hid_t, 3>& attributeDataGroup, int attributeType);
VTKIOHDF_EXPORT std::vector<std::string> GetArrayNames(
  const std::map<int, hid_t>& attributeDataGroup, int attributeType);
///@}

/**
 * Return the name of all children of an HDF group given its path
 */
VTKIOHDF_EXPORT std::vector<std::string> GetOrderedChildrenOfGroup(
  hid_t groupID, const std::string& path);

/**
 * Opens the hdf5 dataset given the 'group' and 'name'.
 * Returns the hdf dataset and sets 'nativeType' and 'dims'.
 * The caller needs to close the returned hid_t manually using H5Dclose or a Scoped Handle if it
 * is not an invalid hid.
 */
VTKIOHDF_EXPORT hid_t OpenDataSet(
  hid_t group, const char* name, hid_t* nativeType, std::vector<hsize_t>& dims);

///@{
/**
 * Reads a vtkDataArray of type T from the attributeType, dataset
 * The array has type 'T' and 'numberOfComponents'. We are reading
 * fileExtent slab from the array. It returns the array or nullptr
 * in case of an error.
 * There are three cases for fileExtent:
 * fileExtent.size() == 0 - in this case we expect a 1D array and we read
 *                          the whole array. Used for field arrays.
 * fileExtent.size()>>1 == ndims - in this case we read a scalar
 * fileExtent.size()>>1 + 1 == ndims - in this case we read an array with
 *                           the number of components > 1.
 */
VTKIOHDF_EXPORT vtkDataArray* NewArrayForGroup(hid_t dataset, hid_t nativeType,
  const std::vector<hsize_t>& dims, const std::vector<hsize_t>& parameterExtent);
VTKIOHDF_EXPORT vtkDataArray* NewArrayForGroup(
  hid_t group, const char* name, const std::vector<hsize_t>& parameterExtent);
///@}

/**
 * Reads a 1D metadata array in a DataArray or a vector of vtkIdType.
 * We read either the whole array for the vector version or a slice
 * specified with (offset, size). For an error we return nullptr or an
 * empty vector.
 */
VTKIOHDF_EXPORT std::vector<vtkIdType> GetMetadata(
  hid_t group, const char* name, hsize_t size, hsize_t offset);

/**
 * Return the field array size (components, tuples) for the HDF group.
 * By default it returns {-1,1} which means to have as many components as necessary
 * and one tuple per step.
 */
VTKIOHDF_EXPORT std::array<vtkIdType, 2> GetFieldArraySize(
  hid_t group, vtkIdType step, std::string name);

/**
 * Methods to query for array offsets for the HDF group when steps are present
 */
VTKIOHDF_EXPORT vtkIdType GetArrayOffset(
  hid_t group, vtkIdType step, int attributeType, std::string name);

///@{
/**
 * Reads and returns a new vtkAbstractArray. The actual type of the array
 * depends on the type of the HDF array. The array is read from the PointData
 * or CellData groups depending on the 'attributeType' parameter.
 */
VTK_DEPRECATED_IN_9_7_0("Deprecated. Please use the std::map version instead.")
VTKIOHDF_EXPORT vtkAbstractArray* NewFieldArray(const std::array<hid_t, 3>& attributeDataGroup,
  const char* name, vtkIdType offset, vtkIdType size, vtkIdType dimMaxSize);
VTKIOHDF_EXPORT vtkAbstractArray* NewFieldArray(const std::map<int, hid_t>& attributeDataGroup,
  const char* name, vtkIdType offset, vtkIdType size, vtkIdType dimMaxSize);
///@}

VTKIOHDF_EXPORT vtkStringArray* NewStringArray(
  hid_t dataset, std::vector<hsize_t> dims, std::vector<hsize_t> fileExtent);
}

VTK_ABI_NAMESPACE_END
#include "vtkHDFUtilities.txx" // for template implementations

#endif
// VTK-HeaderTest-Exclude: vtkHDFUtilities.h
