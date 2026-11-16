// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkPolyhedronCellArray.h"

#include "vtkDataArrayAccessor.h"
#include "vtkIdTypeArray.h"
#include "vtkMath.h"
#include "vtkNew.h"
#include "vtkObjectFactory.h"
#include "vtkPoints.h"
#include "vtkSMPTools.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkPolyhedronCellArray);

namespace
{
//----------------------------------------------------------------------------
// The number of points of the faces of a cell, a point of several faces being counted several
// times.
struct GetCellNumberOfFacePointsImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class FaceOffsetsT, class FaceConnectivityT, class LocationOffsetsT,
    class LocationConnectivityT>
  vtkIdType operator()(FaceOffsetsT* faceOffsets, FaceConnectivityT*,
    LocationOffsetsT* locationOffsets, LocationConnectivityT* locationConnectivity,
    vtkIdType cellId) const
  {
    const auto faceIds = GetCellRange(locationOffsets, locationConnectivity, cellId);
    vtkIdType numPoints = 0;
    for (const vtkIdType faceId : faceIds)
    {
      numPoints += GetFaceSize(faceOffsets, faceId);
    }
    return numPoints;
  }
};

//----------------------------------------------------------------------------
struct GetFaceStreamImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class FaceOffsetsT, class FaceConnectivityT, class LocationOffsetsT,
    class LocationConnectivityT>
  void operator()(FaceOffsetsT* faceOffsets, FaceConnectivityT* faceConnectivity,
    LocationOffsetsT* locationOffsets, LocationConnectivityT* locationConnectivity,
    vtkIdType cellId, vtkIdList* faceStream) const
  {
    const auto faceIds = GetCellRange(locationOffsets, locationConnectivity, cellId);
    const vtkIdType numFaces = faceIds.size();
    if (numFaces == 0)
    {
      return;
    }
    vtkIdType size = 1;
    for (const vtkIdType faceId : faceIds)
    {
      size += 1 + GetFaceSize(faceOffsets, faceId);
    }
    faceStream->SetNumberOfIds(size);
    vtkIdType* stream = faceStream->GetPointer(0);
    *stream++ = numFaces;
    for (const vtkIdType faceId : faceIds)
    {
      const auto points =
        GetCellRange(faceOffsets, faceConnectivity, vtkPolyhedronCellArray::DecodeFaceId(faceId));
      *stream++ = points.size();
      stream = vtkPolyhedronCellArray::IsReversedFaceId(faceId)
        ? std::reverse_copy(points.begin(), points.end(), stream)
        : std::copy(points.begin(), points.end(), stream);
    }
  }
};

//----------------------------------------------------------------------------
// Inserts a cell of npts points into a vtkCellArray, with its typed arrays.
template <typename PointsIterator>
struct InsertNextCellPointsImpl : public vtkCellArray::DispatchUtilities
{
  template <class OffsetsT, class ConnectivityT>
  void operator()(OffsetsT* offsets, ConnectivityT* conn, vtkIdType npts, PointsIterator pts) const
  {
    using ValueType = GetAPIType<OffsetsT>;
    vtkDataArrayAccessor<OffsetsT> offsetsAccessor(offsets);
    vtkDataArrayAccessor<ConnectivityT> connAccessor(conn);
    offsetsAccessor.InsertNext(static_cast<ValueType>(conn->GetNumberOfValues() + npts));
    for (vtkIdType i = 0; i < npts; ++i)
    {
      connAccessor.InsertNext(static_cast<ValueType>(pts[i]));
    }
  }
};

// Copy the faces of a cell into a vtkCellArray, one cell per face.
struct GetCellFacesImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class FaceOffsetsT, class FaceConnectivityT, class LocationOffsetsT,
    class LocationConnectivityT>
  void operator()(FaceOffsetsT* faceOffsets, FaceConnectivityT* faceConnectivity,
    LocationOffsetsT* locationOffsets, LocationConnectivityT* locationConnectivity,
    vtkIdType cellId, vtkCellArray* faces) const
  {
    const auto faceIds = GetCellRange(locationOffsets, locationConnectivity, cellId);
    faces->AllocateExact(faceIds.size(),
      GetCellNumberOfFacePointsImpl{}(
        faceOffsets, faceConnectivity, locationOffsets, locationConnectivity, cellId));
    const auto connectivity = GetRange(faceConnectivity);
    for (const vtkIdType signedId : faceIds)
    {
      const vtkIdType faceId = vtkPolyhedronCellArray::DecodeFaceId(signedId);
      const vtkIdType begin = GetBeginOffset(faceOffsets, faceId);
      const vtkIdType end = GetEndOffset(faceOffsets, faceId);
      if (vtkPolyhedronCellArray::IsReversedFaceId(signedId))
      {
        const auto points = std::make_reverse_iterator(connectivity.begin() + end);
        using InsertPoints = InsertNextCellPointsImpl<decltype(points)>;
        faces->Dispatch(InsertPoints{}, end - begin, points);
      }
      else
      {
        const auto points = connectivity.begin() + begin;
        using InsertPoints = InsertNextCellPointsImpl<decltype(points)>;
        faces->Dispatch(InsertPoints{}, end - begin, points);
      }
    }
  }
};

//----------------------------------------------------------------------------
// Write the faces of the cells in the legacy layout, see ExportLegacyFormat(), and return the
// number of values of the face streams.
struct ExportLegacyFormatImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class FaceOffsetsT, class FaceConnectivityT, class LocationOffsetsT,
    class LocationConnectivityT>
  vtkIdType operator()(FaceOffsetsT* faceOffsets, FaceConnectivityT* faceConnectivity,
    LocationOffsetsT* locationOffsets, LocationConnectivityT* locationConnectivity,
    vtkIdType* faces, vtkIdType* faceLocations) const
  {
    const vtkIdType numCells = locationOffsets->GetNumberOfValues() - 1;
    vtkIdType* stream = faces;
    for (vtkIdType cellId = 0; cellId < numCells; ++cellId)
    {
      const auto faceIds = GetCellRange(locationOffsets, locationConnectivity, cellId);
      if (faceIds.size() == 0)
      {
        faceLocations[cellId] = -1;
        continue;
      }
      faceLocations[cellId] = stream - faces;
      *stream++ = faceIds.size();
      for (const vtkIdType faceId : faceIds)
      {
        const auto points =
          GetCellRange(faceOffsets, faceConnectivity, vtkPolyhedronCellArray::DecodeFaceId(faceId));
        *stream++ = points.size();
        stream = vtkPolyhedronCellArray::IsReversedFaceId(faceId)
          ? std::reverse_copy(points.begin(), points.end(), stream)
          : std::copy(points.begin(), points.end(), stream);
      }
    }
    return stream - faces;
  }
};

//----------------------------------------------------------------------------
// Whether the ids of the face locations are not 0, 1, 2, ... i.e., one forward copy of the faces
// per cell, in cell order.
struct HasSharedFaceIdsImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class OffsetsT, class ConnectivityT>
  bool operator()(OffsetsT*, ConnectivityT* connectivity) const
  {
    vtkIdType expected = 0;
    for (const auto id : GetRange(connectivity))
    {
      if (static_cast<vtkIdType>(id) != expected++)
      {
        return true;
      }
    }
    return false;
  }
};

//----------------------------------------------------------------------------
// Add faceOffset to the ids of the faces of the connectivity of face locations, keeping the sign
// convention: the id -(n+1) of the reverse of the face n becomes -(n+faceOffset+1).
struct OffsetFaceIdsImpl : public vtkPolyhedronCellArray::DispatchUtilities
{
  template <class OffsetsT, class ConnectivityT>
  void operator()(OffsetsT*, ConnectivityT* connectivity, vtkIdType faceOffset) const
  {
    using ValueType = GetAPIType<ConnectivityT>;
    for (auto&& id : GetRange(connectivity))
    {
      const vtkIdType value = static_cast<vtkIdType>(id);
      id = static_cast<ValueType>(value < 0 ? value - faceOffset : value + faceOffset);
    }
  }
};

//----------------------------------------------------------------------------
// Orients the faces of one polyhedron, see vtkPolyhedronCellArray::OrientFaces(). The faces are
// added as stored, with whether the cell reads each in reverse.
class PolyhedronOrienter
{
public:
  void Clear()
  {
    this->Offsets.assign(1, 0);
    this->Points.clear();
    this->Reversed.clear();
  }

  void AddFace(vtkIdType numPoints, const vtkIdType* points, bool reversed)
  {
    this->Points.insert(this->Points.end(), points, points + numPoints);
    this->Offsets.push_back(static_cast<vtkIdType>(this->Points.size()));
    this->Reversed.push_back(reversed);
  }

  bool IsReversed(int face) const { return this->Reversed[face]; }

  // Returns whether the orientation of a face changed. A cell that is not a closed, orientable
  // surface is left as it is.
  bool Orient(vtkPoints* points, bool outward)
  {
    const int numFaces = static_cast<int>(this->Reversed.size());
    if (numFaces == 0)
    {
      return false;
    }
    this->Edges.clear();
    for (int face = 0; face < numFaces; ++face)
    {
      const vtkIdType start = this->Offsets[face];
      const vtkIdType size = this->Offsets[face + 1] - start;
      for (vtkIdType i = 0; i < size; ++i)
      {
        const vtkIdType a = this->Points[start + i];
        const vtkIdType b = this->Points[start + (i + 1) % size];
        // An edge goes forward when the face, read as the cell reads it, goes from low to high.
        const bool forward = (a < b) != this->Reversed[face];
        this->Edges.push_back({ std::min(a, b), std::max(a, b), face, forward });
      }
    }
    std::sort(this->Edges.begin(), this->Edges.end(), [](const Edge& e1, const Edge& e2)
      { return e1.Low < e2.Low || (e1.Low == e2.Low && e1.High < e2.High); });

    bool consistent = true;
    if (this->Neighbors.size() < this->Reversed.size())
    {
      this->Neighbors.resize(this->Reversed.size());
    }
    for (int face = 0; face < numFaces; ++face)
    {
      this->Neighbors[face].clear();
    }
    for (std::size_t i = 0; i < this->Edges.size(); i += 2)
    {
      const Edge& e1 = this->Edges[i];
      if (i + 1 >= this->Edges.size() || this->Edges[i + 1].Low != e1.Low ||
        this->Edges[i + 1].High != e1.High ||
        (i + 2 < this->Edges.size() && this->Edges[i + 2].Low == e1.Low &&
          this->Edges[i + 2].High == e1.High))
      {
        return false;
      }
      const Edge& e2 = this->Edges[i + 1];
      const bool same = e1.Forward == e2.Forward;
      consistent &= !same;
      this->Neighbors[e1.Face].emplace_back(e2.Face, same);
      this->Neighbors[e2.Face].emplace_back(e1.Face, same);
    }

    bool changed = false;
    if (!consistent)
    {
      // Flip faces so that neighbors traverse their common edge in opposite directions.
      this->Flip.assign(numFaces, -1);
      this->Flip[0] = 0;
      this->Queue.assign(1, 0);
      for (std::size_t q = 0; q < this->Queue.size(); ++q)
      {
        const int face = this->Queue[q];
        for (const auto& neighbor : this->Neighbors[face])
        {
          const int flip = this->Flip[face] ^ static_cast<int>(neighbor.second);
          if (this->Flip[neighbor.first] < 0)
          {
            this->Flip[neighbor.first] = flip;
            this->Queue.push_back(neighbor.first);
          }
          else if (this->Flip[neighbor.first] != flip)
          {
            return false;
          }
        }
      }
      if (static_cast<int>(this->Queue.size()) != numFaces)
      {
        return false;
      }
      for (int face = 0; face < numFaces; ++face)
      {
        if (this->Flip[face])
        {
          this->Reversed[face] = !this->Reversed[face];
          changed = true;
        }
      }
    }

    if ((this->Volume(points) < 0.0) == outward)
    {
      this->Reversed.flip();
      changed = true;
    }
    return changed;
  }

private:
  struct Edge
  {
    vtkIdType Low;
    vtkIdType High;
    int Face;
    bool Forward;
  };

  // Six times the volume enclosed by the faces, read as the cell reads them.
  double Volume(vtkPoints* points) const
  {
    double origin[3];
    points->GetPoint(this->Points[0], origin);
    double volume = 0.0;
    for (std::size_t face = 0; face < this->Reversed.size(); ++face)
    {
      const vtkIdType start = this->Offsets[face];
      const vtkIdType size = this->Offsets[face + 1] - start;
      auto point = [&](vtkIdType i, double p[3])
      {
        points->GetPoint(this->Points[start + (this->Reversed[face] ? size - 1 - i : i)], p);
        for (int c = 0; c < 3; ++c)
        {
          p[c] -= origin[c];
        }
      };
      double p0[3], p1[3], p2[3];
      point(0, p0);
      for (vtkIdType i = 1; i + 1 < size; ++i)
      {
        point(i, p1);
        point(i + 1, p2);
        volume += vtkMath::Determinant3x3(p0, p1, p2);
      }
    }
    return volume;
  }

  std::vector<vtkIdType> Offsets;
  std::vector<vtkIdType> Points;
  std::vector<bool> Reversed;
  std::vector<Edge> Edges;
  std::vector<std::vector<std::pair<int, bool>>> Neighbors;
  std::vector<int> Flip;
  std::vector<int> Queue;
};

//----------------------------------------------------------------------------
// Whether the storage of the arrays holds 64-bit values.
bool Is64Bit(vtkCellArray* array)
{
  return array->IsStorage64Bit() || array->IsStorageFixedSize64Bit();
}
} // anonymous namespace

//----------------------------------------------------------------------------
vtkPolyhedronCellArray::vtkPolyhedronCellArray()
  : Faces(vtkSmartPointer<vtkCellArray>::New())
  , FaceLocations(vtkSmartPointer<vtkCellArray>::New())
{
}

//----------------------------------------------------------------------------
vtkPolyhedronCellArray::~vtkPolyhedronCellArray() = default;

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  os << indent << "StorageType: " << this->GetStorageType() << "\n";
  os << indent << "Faces:\n";
  this->Faces->PrintSelf(os, indent.GetNextIndent());
  os << indent << "FaceLocations:\n";
  this->FaceLocations->PrintSelf(os, indent.GetNextIndent());
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::AllocateEstimate(
  vtkIdType numCells, vtkIdType maxFacesPerCell, vtkIdType maxFacePoints)
{
  return this->Faces->AllocateEstimate(numCells * maxFacesPerCell, maxFacePoints) &&
    this->FaceLocations->AllocateEstimate(numCells, maxFacesPerCell);
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::Initialize()
{
  this->Faces->Initialize();
  this->FaceLocations->Initialize();
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::Reset()
{
  this->Faces->Reset();
  this->FaceLocations->Reset();
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::Squeeze()
{
  this->Faces->Squeeze();
  this->FaceLocations->Squeeze();
}

//----------------------------------------------------------------------------
unsigned long vtkPolyhedronCellArray::GetActualMemorySize() const
{
  return this->Faces->GetActualMemorySize() + this->FaceLocations->GetActualMemorySize();
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::DeepCopy(vtkPolyhedronCellArray* other)
{
  if (other == this)
  {
    return;
  }
  this->Faces->DeepCopy(other->Faces);
  this->FaceLocations->DeepCopy(other->FaceLocations);
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::ShallowCopy(vtkPolyhedronCellArray* other)
{
  if (other == this)
  {
    return;
  }
  this->SetData(other->Faces, other->FaceLocations);
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::SetData(vtkCellArray* faces, vtkCellArray* faceLocations)
{
  if (!faces || !faceLocations)
  {
    vtkErrorMacro("Empty faces or face locations.");
    return;
  }
  if (this->Faces != faces || this->FaceLocations != faceLocations)
  {
    this->Faces = faces;
    this->FaceLocations = faceLocations;
    this->Modified();
  }
}

//----------------------------------------------------------------------------
vtkMTimeType vtkPolyhedronCellArray::GetMTime()
{
  return std::max(
    { this->Superclass::GetMTime(), this->Faces->GetMTime(), this->FaceLocations->GetMTime() });
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ConvertTo64BitStorage()
{
  return this->Faces->ConvertTo64BitStorage() && this->FaceLocations->ConvertTo64BitStorage();
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ConvertTo32BitStorage()
{
  return this->Faces->ConvertTo32BitStorage() && this->FaceLocations->ConvertTo32BitStorage();
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ConvertToDefaultStorage()
{
  return this->Faces->ConvertToDefaultStorage() && this->FaceLocations->ConvertToDefaultStorage();
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ConvertToSmallestStorage()
{
  // The ids of FaceLocations are signed: -(n+1) needs as many bits as n+1, so the ids of the
  // faces are 32-bit only if their count is.
  if (this->GetNumberOfFaces() >= std::numeric_limits<vtkTypeInt32>::max())
  {
    return this->ConvertTo64BitStorage();
  }
  vtkCellArray* faces = this->Faces;
  vtkCellArray* locations = this->FaceLocations;
  if (!faces->ConvertToSmallestStorage() || !locations->ConvertToSmallestStorage())
  {
    return false;
  }
  // Give both arrays the same storage type, otherwise Dispatch() uses the Generic one.
  const bool is64Bit = Is64Bit(faces) || Is64Bit(locations);
  if (faces->IsStorageFixedSize() && locations->IsStorageFixedSize())
  {
    return is64Bit
      ? faces->ConvertToFixedSize64BitStorage() && locations->ConvertToFixedSize64BitStorage()
      : faces->ConvertToFixedSize32BitStorage() && locations->ConvertToFixedSize32BitStorage();
  }
  return is64Bit ? this->ConvertTo64BitStorage() : this->ConvertTo32BitStorage();
}

//----------------------------------------------------------------------------
vtkIdType vtkPolyhedronCellArray::GetCellNumberOfFacePoints(vtkIdType cellId) const
{
  return this->Dispatch(GetCellNumberOfFacePointsImpl{}, cellId);
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::GetFacePoints(vtkIdType cellId, int face, vtkIdList* pts) const
{
  vtkIdType npts = 0;
  const vtkIdType* ids = nullptr;
  this->GetFacePoints(cellId, face, npts, ids, pts);
  if (ids != pts->GetPointer(0))
  {
    pts->SetNumberOfIds(npts);
    std::copy_n(ids, npts, pts->GetPointer(0));
  }
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::GetFaceStream(vtkIdType cellId, vtkIdList* faceStream) const
{
  faceStream->Reset();
  this->Dispatch(GetFaceStreamImpl{}, cellId, faceStream);
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::GetCellFaces(vtkIdType cellId, vtkCellArray* faces) const
{
  faces->Reset();
  this->Dispatch(GetCellFacesImpl{}, cellId, faces);
}

//----------------------------------------------------------------------------
vtkIdType vtkPolyhedronCellArray::InsertNextCell(vtkIdType numFaces, const vtkIdType* faceStream)
{
  vtkIdType faceId = this->Faces->GetNumberOfCells();
  const vtkIdType cellId = this->FaceLocations->InsertNextCell(static_cast<int>(numFaces));
  for (vtkIdType face = 0; face < numFaces; ++face)
  {
    this->FaceLocations->InsertCellPoint(faceId++);
  }
  for (vtkIdType face = 0; face < numFaces; ++face)
  {
    const vtkIdType npts = faceStream[0];
    this->Faces->InsertNextCell(npts, faceStream + 1);
    faceStream += npts + 1;
  }
  this->Modified();
  return cellId;
}

//----------------------------------------------------------------------------
vtkIdType vtkPolyhedronCellArray::InsertNextCell(vtkCellArray* faces)
{
  const vtkIdType numFaces = faces->GetNumberOfCells();
  vtkIdType faceId = this->Faces->GetNumberOfCells();
  const vtkIdType cellId = this->FaceLocations->InsertNextCell(static_cast<int>(numFaces));
  for (vtkIdType face = 0; face < numFaces; ++face)
  {
    this->FaceLocations->InsertCellPoint(faceId++);
  }
  this->Faces->Append(faces);
  this->Modified();
  return cellId;
}

//----------------------------------------------------------------------------
vtkIdType vtkPolyhedronCellArray::InsertEmptyCells(vtkIdType numCells)
{
  vtkIdType cellId = -1;
  for (vtkIdType i = 0; i < numCells; ++i)
  {
    cellId = this->FaceLocations->InsertNextCell(0);
  }
  this->Modified();
  return cellId;
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::HasSharedFaces() const
{
  // The cache is valid while neither this nor its arrays are modified. GetMTime() is not const.
  const vtkMTimeType mtime = const_cast<vtkPolyhedronCellArray*>(this)->GetMTime();
  if (mtime == this->SharedFacesMTime)
  {
    return this->SharedFaces;
  }
  this->SharedFaces =
    this->GetNumberOfFaces() != this->FaceLocations->GetNumberOfConnectivityIds() ||
    this->FaceLocations->Dispatch(HasSharedFaceIdsImpl{});
  this->SharedFacesMTime = mtime;
  return this->SharedFaces;
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::DuplicateSharedFaces()
{
  this->DuplicateSharedFaces(this);
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::DuplicateSharedFaces(vtkPolyhedronCellArray* source)
{
  if (!source->HasSharedFaces())
  {
    if (source != this)
    {
      this->ShallowCopy(source);
    }
    return;
  }
  const vtkIdType numCells = source->GetNumberOfCells();
  vtkNew<vtkCellArray> faces;
  vtkNew<vtkCellArray> locations;
  if (Is64Bit(source->Faces) || Is64Bit(source->FaceLocations))
  {
    faces->Use64BitStorage();
    locations->Use64BitStorage();
  }
  else
  {
    faces->Use32BitStorage();
    locations->Use32BitStorage();
  }
  vtkIdType numFacePoints = 0;
  for (vtkIdType cellId = 0; cellId < numCells; ++cellId)
  {
    numFacePoints += source->GetCellNumberOfFacePoints(cellId);
  }
  const vtkIdType numFaceUses = source->FaceLocations->GetNumberOfConnectivityIds();
  faces->AllocateExact(numFaceUses, numFacePoints);
  locations->AllocateExact(numCells, numFaceUses);
  vtkNew<vtkIdList> pts;
  vtkIdType faceId = 0;
  for (vtkIdType cellId = 0; cellId < numCells; ++cellId)
  {
    const int numFaces = source->GetCellNumberOfFaces(cellId);
    locations->InsertNextCell(numFaces);
    for (int face = 0; face < numFaces; ++face)
    {
      locations->InsertCellPoint(faceId++);
      source->GetFacePoints(cellId, face, pts);
      faces->InsertNextCell(pts);
    }
  }
  this->SetData(faces, locations);
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::Validate() const
{
  const vtkIdType numCells = this->GetNumberOfCells();
  const vtkIdType numFaces = this->GetNumberOfFaces();
  std::vector<unsigned char> uses(static_cast<std::size_t>(numFaces), 0);
  for (vtkIdType cellId = 0; cellId < numCells; ++cellId)
  {
    const int numCellFaces = this->GetCellNumberOfFaces(cellId);
    for (int face = 0; face < numCellFaces; ++face)
    {
      const vtkIdType faceId = DecodeFaceId(this->GetSignedFaceId(cellId, face));
      if (faceId >= numFaces)
      {
        vtkErrorMacro("The face " << face << " of the cell " << cellId << " refers to the face "
                                  << faceId << ", but there are " << numFaces << " faces.");
        return false;
      }
      if (++uses[faceId] > 2)
      {
        vtkErrorMacro("The face " << faceId << " is used by more than two cells, found again in "
                                  << "the face " << face << " of the cell " << cellId << ".");
        return false;
      }
    }
  }
  return true;
}

//----------------------------------------------------------------------------
vtkIdType vtkPolyhedronCellArray::OrientFaces(vtkPoints* points, bool outward)
{
  if (!points)
  {
    return 0;
  }
  std::atomic<vtkIdType> changed(0);
  vtkSMPTools::For(0, this->GetNumberOfCells(),
    [&](vtkIdType begin, vtkIdType end)
    {
      PolyhedronOrienter orienter;
      vtkNew<vtkIdList> tempIds;
      std::vector<vtkIdType> faceIds;
      vtkIdType localChanged = 0;
      for (vtkIdType cellId = begin; cellId < end; ++cellId)
      {
        const int numFaces = this->GetCellNumberOfFaces(cellId);
        if (numFaces == 0)
        {
          continue;
        }
        orienter.Clear();
        faceIds.resize(numFaces);
        for (int face = 0; face < numFaces; ++face)
        {
          const vtkIdType signedId = this->GetSignedFaceId(cellId, face);
          faceIds[face] = DecodeFaceId(signedId);
          vtkIdType numPoints;
          const vtkIdType* facePoints;
          this->Faces->GetCellAtId(faceIds[face], numPoints, facePoints, tempIds);
          orienter.AddFace(numPoints, facePoints, IsReversedFaceId(signedId));
        }
        if (!orienter.Orient(points, outward))
        {
          continue;
        }
        for (int face = 0; face < numFaces; ++face)
        {
          faceIds[face] = EncodeFaceId(faceIds[face], orienter.IsReversed(face));
        }
        this->FaceLocations->ReplaceCellAtId(cellId, numFaces, faceIds.data());
        ++localChanged;
      }
      changed += localChanged;
    });
  if (changed > 0)
  {
    this->FaceLocations->Modified();
    this->Modified();
  }
  return changed;
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::Append(vtkPolyhedronCellArray* source, vtkIdType pointOffset)
{
  const vtkIdType faceOffset = this->Faces->GetNumberOfCells();
  this->Faces->Append(source->Faces, pointOffset);
  if (faceOffset == 0)
  {
    this->FaceLocations->Append(source->FaceLocations, 0);
  }
  else
  {
    // vtkCellArray::Append() adds the offset to every id, which would move a reversed face
    // -(n+1) the wrong way, so the offset is applied here, on a copy of the source.
    vtkNew<vtkCellArray> locations;
    locations->DeepCopy(source->FaceLocations);
    if (!Is64Bit(locations) &&
      faceOffset + source->GetNumberOfFaces() >= std::numeric_limits<vtkTypeInt32>::max())
    {
      locations->ConvertTo64BitStorage();
    }
    locations->Dispatch(OffsetFaceIdsImpl{}, faceOffset);
    this->FaceLocations->Append(locations, 0);
  }
  this->Modified();
}

//----------------------------------------------------------------------------
void vtkPolyhedronCellArray::ExportLegacyFormat(
  vtkIdTypeArray* faces, vtkIdTypeArray* faceLocations)
{
  // At most one value per cell, per face of a cell, and per point of a face of a cell. A face
  // shared between cells is written once for each.
  vtkIdType size = this->GetNumberOfCells() + this->FaceLocations->GetNumberOfConnectivityIds();
  for (vtkIdType cellId = 0; cellId < this->GetNumberOfCells(); ++cellId)
  {
    size += this->GetCellNumberOfFacePoints(cellId);
  }
  faces->SetNumberOfValues(size);
  faceLocations->SetNumberOfValues(this->GetNumberOfCells());
  faces->SetNumberOfValues(
    this->Dispatch(ExportLegacyFormatImpl{}, faces->GetPointer(0), faceLocations->GetPointer(0)));
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ImportLegacyFormat(
  vtkIdTypeArray* faces, vtkIdTypeArray* faceLocations)
{
  return this->ImportLegacyFormat(faces->GetPointer(0), faces->GetNumberOfValues(),
    faceLocations->GetPointer(0), faceLocations->GetNumberOfValues());
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::ImportLegacyFormat(const vtkIdType* faces, vtkIdType facesLength,
  const vtkIdType* faceLocations, vtkIdType numberOfCells)
{
  vtkNew<vtkPolyhedronCellArray> imported;
  if (!imported->AppendLegacyFormat(faces, facesLength, faceLocations, numberOfCells))
  {
    return false;
  }
  this->Faces->DeepCopy(imported->Faces);
  this->FaceLocations->DeepCopy(imported->FaceLocations);
  this->Modified();
  return true;
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::AppendLegacyFormat(
  vtkIdTypeArray* faces, vtkIdTypeArray* faceLocations, vtkIdType ptOffset)
{
  return this->AppendLegacyFormat(faces->GetPointer(0), faces->GetNumberOfValues(),
    faceLocations->GetPointer(0), faceLocations->GetNumberOfValues(), ptOffset);
}

//----------------------------------------------------------------------------
bool vtkPolyhedronCellArray::AppendLegacyFormat(const vtkIdType* faces, vtkIdType facesLength,
  const vtkIdType* faceLocations, vtkIdType numberOfCells, vtkIdType ptOffset)
{
  // Check the layout first, so that this is left unchanged if it is corrupt: the face stream of
  // every cell with faces must be in the faces.
  for (vtkIdType cellId = 0; cellId < numberOfCells; ++cellId)
  {
    vtkIdType pos = faceLocations[cellId];
    if (pos < 0)
    {
      continue;
    }
    if (pos >= facesLength || faces[pos] < 0)
    {
      return false;
    }
    const vtkIdType cellFaces = faces[pos++];
    for (vtkIdType face = 0; face < cellFaces; ++face)
    {
      if (pos >= facesLength || faces[pos] < 0 || pos + 1 + faces[pos] > facesLength)
      {
        return false;
      }
      pos += 1 + faces[pos];
    }
  }
  std::vector<vtkIdType> points;
  vtkIdType faceId = this->Faces->GetNumberOfCells();
  for (vtkIdType cellId = 0; cellId < numberOfCells; ++cellId)
  {
    vtkIdType pos = faceLocations[cellId];
    const vtkIdType cellFaces = pos < 0 ? 0 : faces[pos++];
    this->FaceLocations->InsertNextCell(static_cast<int>(cellFaces));
    for (vtkIdType face = 0; face < cellFaces; ++face)
    {
      this->FaceLocations->InsertCellPoint(faceId++);
      const vtkIdType npts = faces[pos++];
      points.resize(npts);
      std::transform(faces + pos, faces + pos + npts, points.begin(),
        [ptOffset](vtkIdType id) { return id + ptOffset; });
      this->Faces->InsertNextCell(npts, points.data());
      pos += npts;
    }
  }
  this->Modified();
  return true;
}
VTK_ABI_NAMESPACE_END
