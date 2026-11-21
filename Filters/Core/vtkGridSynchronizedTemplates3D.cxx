// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
#include "vtkSynchronizedTemplates3D.h"

#include "vtkArrayDispatch.h"
#include "vtkArrayDispatchDataSetArrayList.h"
#include "vtkCellArray.h"
#include "vtkCellData.h"
#include "vtkDataArrayRange.h"
#include "vtkDoubleArray.h"
#include "vtkFloatArray.h"
#include "vtkGridSynchronizedTemplates3D.h"
#include "vtkIdListCollection.h"
#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkMath.h"
#include "vtkObjectFactory.h"
#include "vtkPointData.h"
#include "vtkPolyData.h"
#include "vtkPolygonBuilder.h"
#include "vtkSmartPointer.h"
#include "vtkStreamingDemandDrivenPipeline.h"
#include "vtkStructuredGrid.h"
#include "vtkStructuredPoints.h"

#include <cmath>

VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkGridSynchronizedTemplates3D);

//------------------------------------------------------------------------------
// Description:
// Construct object with initial scalar range (0,1) and single contour value
// of 0.0. The ImageRange are set to extract the first k-plane.
vtkGridSynchronizedTemplates3D::vtkGridSynchronizedTemplates3D()
{
  this->ContourValues = vtkContourValues::New();
  this->ComputeNormals = 1;
  this->ComputeGradients = 0;
  this->ComputeScalars = 1;
  this->GenerateTriangles = 1;

  this->MinimumPieceSize[0] = 10;
  this->MinimumPieceSize[1] = 10;
  this->MinimumPieceSize[2] = 10;

  this->OutputPointsPrecision = vtkAlgorithm::DEFAULT_PRECISION;

  // by default process active point scalars
  this->DeclareInputArray(0, "scalars", "The scalars contoured at the contour values",
    vtkDataSetAttributes::SCALARS, 0, vtkDataObject::FIELD_ASSOCIATION_POINTS);
}

//------------------------------------------------------------------------------
vtkGridSynchronizedTemplates3D::~vtkGridSynchronizedTemplates3D()
{
  this->ContourValues->Delete();
}

//------------------------------------------------------------------------------
void vtkGridSynchronizedTemplates3D::SetInputMemoryLimit(long vtkNotUsed(limit))
{
  vtkErrorMacro(<< "This filter no longer supports a memory limit.");
  vtkErrorMacro(<< "This filter no longer initiates streaming.");
  vtkErrorMacro(<< "Please use a .... after this filter to achieve similar functionality.");
}

//------------------------------------------------------------------------------
// Description:
// Overload standard modified time function. If contour values are modified,
// then this object is modified as well.
vtkMTimeType vtkGridSynchronizedTemplates3D::GetMTime()
{
  vtkMTimeType mTime = this->Superclass::GetMTime();
  vtkMTimeType mTime2 = this->ContourValues->GetMTime();

  mTime = (mTime2 > mTime ? mTime2 : mTime);
  return mTime;
}

//------------------------------------------------------------------------------
static void vtkGridSynchronizedTemplates3DInitializeOutput(int* ext, int precision,
  vtkStructuredGrid* input, vtkPolyData* o, vtkFloatArray* scalars, vtkFloatArray* normals,
  vtkFloatArray* gradients, vtkDataArray* inScalars)
{
  vtkIdType estimatedSize = static_cast<vtkIdType>(pow(
    static_cast<double>(ext[1] - ext[0] + 1) * (ext[3] - ext[2] + 1) * (ext[5] - ext[4] + 1), .75));
  estimatedSize = std::max<vtkIdType>(estimatedSize, 1024);

  vtkNew<vtkPoints> newPts;

  // set precision for the points in the output
  if (precision == vtkAlgorithm::DEFAULT_PRECISION)
  {
    vtkPointSet* inputPointSet = vtkPointSet::SafeDownCast(input);
    if (inputPointSet)
    {
      newPts->SetDataType(inputPointSet->GetPoints()->GetDataType());
    }
    else
    {
      newPts->SetDataType(VTK_FLOAT);
    }
  }
  else if (precision == vtkAlgorithm::SINGLE_PRECISION)
  {
    newPts->SetDataType(VTK_FLOAT);
  }
  else if (precision == vtkAlgorithm::DOUBLE_PRECISION)
  {
    newPts->SetDataType(VTK_DOUBLE);
  }

  newPts->Reserve(estimatedSize);
  vtkNew<vtkCellArray> newPolys;
  newPolys->AllocateEstimate(estimatedSize, 3);
  o->SetPoints(newPts);
  o->SetPolys(newPolys);

  o->GetPointData()->CopyAllOn();

  // It is more efficient to just create the scalar array
  // rather than redundantly interpolate the scalars.
  if (input->GetPointData()->GetScalars() == inScalars)
  {
    o->GetPointData()->CopyScalarsOff();
  }
  else
  {
    o->GetPointData()->CopyFieldOff(inScalars->GetName());
  }

  if (normals)
  {
    normals->SetNumberOfComponents(3);
    normals->ReserveTuples(estimatedSize);
    normals->SetName("Normals");
  }
  if (gradients)
  {
    gradients->SetNumberOfComponents(3);
    gradients->ReserveTuples(estimatedSize);
    gradients->SetName("Gradients");
  }
  if (scalars)
  {
    scalars->ReserveTuples(estimatedSize);
    scalars->SetName("Scalars");
  }

  // It is more efficient to just create the scalar array
  o->GetPointData()->InterpolateAllocate(input->GetPointData(), estimatedSize, estimatedSize / 2);
  o->GetCellData()->CopyAllocate(input->GetCellData(), estimatedSize, estimatedSize / 2);
}

//------------------------------------------------------------------------------
// Close to central differences for a grid as I could get.
// Given a linear gradient assumption find gradient that minimizes
// error squared for + and - (*3) neighbors).
template <class TScalarIter, class TPointIter>
void ComputeGridPointGradient(int i, int j, int k, VTK_FUTURE_CONST int inExt[6], vtkIdType incY,
  vtkIdType incZ, TScalarIter& sc, TPointIter& pt, double g[3])
{
  int count = 0;

  if (i == 2 && k == 2)
  {
    count = 0;
  }

  double N[6][3];
  double s[6];

  // x-direction
  if (i > inExt[0])
  {
    TPointIter p2 = pt - 3;
    TScalarIter s2 = sc - 1;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }
  if (i < inExt[1])
  {
    TPointIter p2 = pt + 3;
    TScalarIter s2 = sc + 1;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }

  // y-direction
  if (j > inExt[2])
  {
    TPointIter p2 = pt - 3 * incY;
    TScalarIter s2 = sc - incY;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }
  if (j < inExt[3])
  {
    TPointIter p2 = pt + 3 * incY;
    TScalarIter s2 = sc + incY;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }

  // z-direction
  if (k > inExt[4])
  {
    TPointIter p2 = pt - 3 * incZ;
    TScalarIter s2 = sc - incZ;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }
  if (k < inExt[5])
  {
    TPointIter p2 = pt + 3 * incZ;
    TScalarIter s2 = sc + incZ;
    N[count][0] = p2[0] - pt[0];
    N[count][1] = p2[1] - pt[1];
    N[count][2] = p2[2] - pt[2];
    s[count] = static_cast<double>(*s2) - static_cast<double>(*sc);
    ++count;
  }

  // compute transpose(N)N.
  // since this will be a symmetric matrix, we could make the
  // computation a little more efficient.
  double NtN[3][3];
  for (i = 0; i < 3; ++i)
  {
    for (j = 0; j < 3; ++j)
    {
      double sum = 0.0;
      for (k = 0; k < count; ++k)
      {
        sum += N[k][i] * N[k][j];
      }
      NtN[i][j] = sum;
    }
  }
  // compute the inverse of NtN
  // We have to setup a double** for the invert matrix call (@#$%!&%$!)
  double* NtN2[3];
  NtN2[0] = &(NtN[0][0]);
  NtN2[1] = &(NtN[1][0]);
  NtN2[2] = &(NtN[2][0]);
  double NtNi[3][3];
  double* NtNi2[3];
  NtNi2[0] = &(NtNi[0][0]);
  NtNi2[1] = &(NtNi[1][0]);
  NtNi2[2] = &(NtNi[2][0]);
  int tmpIntArray[3];
  double tmpDoubleArray[3];
  if (vtkMath::InvertMatrix(NtN2, NtNi2, 3, tmpIntArray, tmpDoubleArray) == 0)
  {
    vtkGenericWarningMacro("Cannot compute gradient of grid");
    return;
  }

  // compute transpose(N)s.
  double Nts[3];
  for (i = 0; i < 3; ++i)
  {
    double sum = 0.0;
    for (j = 0; j < count; ++j)
    {
      sum += N[j][i] * s[j];
    }
    Nts[i] = sum;
  }

  // now compute gradient
  for (i = 0; i < 3; ++i)
  {
    double sum = 0.0;
    for (j = 0; j < 3; ++j)
    {
      sum += NtNi[j][i] * Nts[j];
    }
    g[i] = sum;
  }
}

//------------------------------------------------------------------------------
#define VTK_CSP3PA(i2, j2, k2, s, p, grad, norm)                                                   \
  do                                                                                               \
  {                                                                                                \
    if (NeedGradients)                                                                             \
    {                                                                                              \
      if (!g0)                                                                                     \
      {                                                                                            \
        ComputeGridPointGradient(i, j, k, inExt, incY, incZ, s0, p0, n0);                          \
        g0 = 1;                                                                                    \
      }                                                                                            \
      double n1[3];                                                                                \
      ComputeGridPointGradient(i2, j2, k2, inExt, incY, incZ, s, p, n1);                           \
      for (int jj = 0; jj < 3; jj++)                                                               \
      {                                                                                            \
        grad[jj] = n0[jj] + t * (n1[jj] - n0[jj]);                                                 \
      }                                                                                            \
      if (ComputeGradients)                                                                        \
      {                                                                                            \
        newGradients->InsertNextTuple(grad);                                                       \
      }                                                                                            \
      if (ComputeNormals)                                                                          \
      {                                                                                            \
        norm[0] = -grad[0];                                                                        \
        norm[1] = -grad[1];                                                                        \
        norm[2] = -grad[2];                                                                        \
        vtkMath::Normalize(norm);                                                                  \
        newNormals->InsertNextTuple(norm);                                                         \
      }                                                                                            \
    }                                                                                              \
    if (ComputeScalars)                                                                            \
    {                                                                                              \
      newScalars->InsertNextTuple(&value);                                                         \
    }                                                                                              \
  } while (false)

namespace
{
class CellVisibility
{
public:
  CellVisibility(vtkStructuredGrid* structuredGrid)
    : MASKED_CELL_VALUE(vtkDataSetAttributes::HIDDENCELL | vtkDataSetAttributes::REFINEDCELL)
    , InputStructuredGrid(structuredGrid)
    , InputCellGhostArray(nullptr)
  {
    if (this->InputStructuredGrid->HasAnyBlankCells() &&
      !this->InputStructuredGrid->HasAnyBlankPoints())
    {
      // Using direct pointer access to ghost cell array;
      this->Procedure = CELLS;
      this->InputCellGhostArray = this->InputStructuredGrid->GetCellGhostArray()->GetPointer(0);
    }
    else if (this->InputStructuredGrid->HasAnyBlankPoints())
    {
      // If blank points or a combination are present, fall back to
      // vtkStructuredGrid::IsCellVisible;
      this->Procedure = POINTS;
    }
    else
    {
      // All cells are visible
      this->Procedure = NONE;
    }
  }
  bool operator()(vtkIdType id) const
  {
    switch (Procedure)
    {
      case CELLS:
        return !(this->InputCellGhostArray[id] & this->MASKED_CELL_VALUE);
      case POINTS:
        return this->InputStructuredGrid->IsCellVisible(id);
      case NONE:
      default:
        return true;
    }
  }

private:
  unsigned char MASKED_CELL_VALUE;
  vtkStructuredGrid* InputStructuredGrid;
  unsigned char* InputCellGhostArray;
  enum MatchingMethod
  {
    CELLS,
    POINTS,
    NONE
  };
  MatchingMethod Procedure;
};
}

//------------------------------------------------------------------------------
// Contouring filter specialized for structured grids
template <int TupleSize>
struct ContourGridFunctor
{
  template <class TPArray, class TSArray>
  void operator()(TPArray* pointArray, TSArray* scalarArray, vtkGridSynchronizedTemplates3D* self,
    int* exExt, vtkStructuredGrid* input, vtkPolyData* output, vtkDataArray* inScalars,
    bool outputTriangles)
  {
    vtkTypeBool ComputeScalars = self->GetComputeScalars();
    vtkSmartPointer<vtkFloatArray> newScalars;
    if (ComputeScalars)
    {
      newScalars = vtkSmartPointer<vtkFloatArray>::New();
    }
    vtkTypeBool ComputeNormals = self->GetComputeNormals();
    vtkSmartPointer<vtkFloatArray> newNormals;
    if (ComputeNormals)
    {
      newNormals = vtkSmartPointer<vtkFloatArray>::New();
    }
    vtkTypeBool ComputeGradients = self->GetComputeGradients();
    vtkSmartPointer<vtkFloatArray> newGradients;
    if (ComputeGradients)
    {
      newGradients = vtkSmartPointer<vtkFloatArray>::New();
    }
    vtkGridSynchronizedTemplates3DInitializeOutput(exExt, self->GetOutputPointsPrecision(), input,
      output, newScalars, newNormals, newGradients, inScalars);
    // Used to be passed in as parameteters.
    vtkPoints* newPts = output->GetPoints();
    vtkCellArray* newPolys = output->GetPolys();

    // this is an exploded execute extent.
    int XMin = exExt[0];
    int XMax = exExt[1];
    int YMin = exExt[2];
    int YMax = exExt[3];
    int ZMin = exExt[4];
    int ZMax = exExt[5];
    VTK_FUTURE_CONST int* inExt = input->GetExtent();
    // to skip over an x row of the input.
    vtkIdType incY = inExt[1] - inExt[0] + 1;
    // to skip over an xy slice of the input.
    vtkIdType incZ = (inExt[3] - inExt[2] + 1) * incY;

    vtkIdType xdim = exExt[1] - exExt[0] + 1;
    vtkIdType ydim = exExt[3] - exExt[2] + 1;
    vtkIdType zdim = exExt[5] - exExt[4] + 1;
    // Kens increments, probably to do with edge array
    vtkIdType zstep = xdim * ydim;
    vtkIdType yisectstep = xdim * 3;
    // compute offsets probably how to get to the edges in the edge array.
    vtkIdType offsets[12];
    offsets[0] = -xdim * 3;
    offsets[1] = -xdim * 3 + 1;
    offsets[2] = -xdim * 3 + 2;
    offsets[3] = -xdim * 3 + 4;
    offsets[4] = -xdim * 3 + 5;
    offsets[5] = 0;
    offsets[6] = 2;
    offsets[7] = 5;
    offsets[8] = (zstep - xdim) * 3;
    offsets[9] = (zstep - xdim) * 3 + 1;
    offsets[10] = (zstep - xdim) * 3 + 4;
    offsets[11] = zstep * 3;

    // allocate storage array
    std::vector<vtkIdType> isect1(xdim * ydim * 3 * 2);
    // set impossible edges to -1
    for (int i = 0; i < ydim; i++)
    {
      isect1[(i + 1) * xdim * 3 - 3] = -1;
      isect1[(i + 1) * xdim * 3 * 2 - 3] = -1;
    }
    for (int i = 0; i < xdim; i++)
    {
      isect1[((ydim - 1) * xdim + i) * 3 + 1] = -1;
      isect1[((ydim - 1) * xdim + i) * 3 * 2 + 1] = -1;
    }

    bool abort = false;
    vtkIdType numContours = self->GetNumberOfContours();
    double* values = self->GetValues();
    auto points = vtk::DataArrayValueRange<3>(pointArray).begin();
    auto scalars = vtk::DataArrayValueRange<TupleSize>(scalarArray).begin();
    bool NeedGradients = ComputeGradients || ComputeNormals;
    vtkPointData* outPD = output->GetPointData();
    vtkPointData* inPD = input->GetPointData();
    CellVisibility isCellVisible(input);
    vtkPolygonBuilder polyBuilder;
    vtkCellData* outCD = output->GetCellData();
    vtkCellData* inCD = input->GetCellData();
    vtkNew<vtkIdListCollection> polys;

    const int checkAbortInterval = std::min((XMax - XMin) / 10 + 1, 1000);
    const int totalIterationCount = xdim * ydim * zdim * numContours;
    int processedIterations = 0;

    // for each contour

    for (int vidx = 0; vidx < numContours && !abort; vidx++)
    {
      double value = values[vidx];
      //  skip any slices which are overlap for computing gradients.
      auto inPtPtrZ =
        points + 3 * ((ZMin - inExt[4]) * incZ + (YMin - inExt[2]) * incY + (XMin - inExt[0]));
      auto inPtrZ =
        scalars + ((ZMin - inExt[4]) * incZ + (YMin - inExt[2]) * incY + (XMin - inExt[0]));

      //==================================================================
      for (int k = ZMin; k <= ZMax && !abort; k++)
      {
        vtkIdType* isect1Ptr;
        vtkIdType* isect2Ptr;
        // swap the buffers
        if (k % 2)
        {
          offsets[8] = (zstep - xdim) * 3;
          offsets[9] = (zstep - xdim) * 3 + 1;
          offsets[10] = (zstep - xdim) * 3 + 4;
          offsets[11] = zstep * 3;
          isect1Ptr = isect1.data();
          isect2Ptr = isect1.data() + xdim * ydim * 3;
        }
        else
        {
          offsets[8] = (-zstep - xdim) * 3;
          offsets[9] = (-zstep - xdim) * 3 + 1;
          offsets[10] = (-zstep - xdim) * 3 + 4;
          offsets[11] = -zstep * 3;
          isect1Ptr = isect1.data() + xdim * ydim * 3;
          isect2Ptr = isect1.data();
        }

        auto inPtPtrY = inPtPtrZ;
        auto inPtrY = inPtrZ;
        for (int j = YMin; j <= YMax && !abort; j++)
        {
          // We need to know the edgePointId's for interpolating attributes.
          // Should not impact performance here/
          vtkIdType edgePtId = (j - inExt[2]) * incY + (k - inExt[4]) * incZ;
          // Increments are different for cells.
          // Since the cells are not contoured until the second row of templates,
          // subtract 1 from i,j,and k.  Note: first cube is formed when i=0, j=1, and k=1.
          vtkIdType inCellId = (XMin - inExt[0]) +
            static_cast<vtkIdType>(inExt[1] - inExt[0]) *
              ((j - inExt[2] - 1) +
                static_cast<vtkIdType>(k - inExt[4] - 1) * (inExt[3] - inExt[2]));

          auto p1 = inPtPtrY;
          auto s1 = inPtrY;
          int v1 = (*s1 < value ? 0 : 1);
          auto inPtPtrX = inPtPtrY;
          auto inPtrX = inPtrY;
          // inCellId is ised to keep track of ids for copying cell attributes.
          for (int i = XMin; i <= XMax; i++, inCellId++)
          {
            if (i % checkAbortInterval == 0 && i != 0)
            {
              processedIterations += checkAbortInterval;
              double progress = static_cast<double>(processedIterations) / totalIterationCount;
              self->UpdateProgress(progress);
              if (self->CheckAbortAndInvoke())
              {
                abort = true;
                break;
              }
            }
            auto p0 = p1;
            auto s0 = s1;
            int v0 = v1;
            // this flag keeps up from computing gradient for grid point 0 twice.
            int g0 = 0;
            double n0[3]; // used in gradient macro
            *isect2Ptr = -1;
            *(isect2Ptr + 1) = -1;
            *(isect2Ptr + 2) = -1;
            if (i < XMax)
            {
              p1 = (inPtPtrX + 3);
              s1 = (inPtrX + 1);
              v1 = (*s1 < value ? 0 : 1);
              if (v0 ^ v1)
              {
                // watch for degenerate points
                if (*s0 == value)
                {
                  if (i > XMin && *(isect2Ptr - 3) > -1)
                  {
                    *isect2Ptr = *(isect2Ptr - 3);
                  }
                  else if (j > XMin && *(isect2Ptr - yisectstep + 1) > -1)
                  {
                    *isect2Ptr = *(isect2Ptr - yisectstep + 1);
                  }
                  else if (k > ZMin && *(isect1Ptr + 2) > -1)
                  {
                    *isect2Ptr = *(isect1Ptr + 2);
                  }
                }
                else if (*s1 == value)
                {
                  if (j > YMin && *(isect2Ptr - yisectstep + 4) > -1)
                  {
                    *isect2Ptr = *(isect2Ptr - yisectstep + 4);
                  }
                  else if (k > ZMin && i < XMax && *(isect1Ptr + 5) > -1)
                  {
                    *isect2Ptr = *(isect1Ptr + 5);
                  }
                }
                // if the edge has not been set yet then it is a new point
                if (*isect2Ptr == -1)
                {
                  double t = (value - static_cast<double>(*s0)) /
                    (static_cast<double>(*s1) - static_cast<double>(*s0));
                  double x[3];
                  x[0] = p0[0] + t * (p1[0] - p0[0]);
                  x[1] = p0[1] + t * (p1[1] - p0[1]);
                  x[2] = p0[2] + t * (p1[2] - p0[2]);
                  *isect2Ptr = newPts->InsertNextPoint(x);
                  double grad[3];
                  double norm[3];
                  VTK_CSP3PA(i + 1, j, k, s1, p1, grad, norm);
                  outPD->InterpolateEdge(inPD, *isect2Ptr, edgePtId, edgePtId + 1, t);
                }
              }
            }
            if (j < YMax)
            {
              auto p2 = (inPtPtrX + incY * 3);
              auto s2 = (inPtrX + incY);
              int v2 = (*s2 < value ? 0 : 1);
              if (v0 ^ v2)
              {
                // watch for degen points
                if (*s0 == value)
                {
                  if (*isect2Ptr > -1)
                  {
                    *(isect2Ptr + 1) = *isect2Ptr;
                  }
                  else if (i > XMin && *(isect2Ptr - 3) > -1)
                  {
                    *(isect2Ptr + 1) = *(isect2Ptr - 3);
                  }
                  else if (j > YMin && *(isect2Ptr - yisectstep + 1) > -1)
                  {
                    *(isect2Ptr + 1) = *(isect2Ptr - yisectstep + 1);
                  }
                  else if (k > ZMin && *(isect1Ptr + 2) > -1)
                  {
                    *(isect2Ptr + 1) = *(isect1Ptr + 2);
                  }
                }
                else if (*s2 == value && k > ZMin && *(isect1Ptr + yisectstep + 2) > -1)
                {
                  *(isect2Ptr + 1) = *(isect1Ptr + yisectstep + 2);
                }
                // if the edge has not been set yet then it is a new point
                if (*(isect2Ptr + 1) == -1)
                {
                  double t = (value - static_cast<double>(*s0)) /
                    (static_cast<double>(*s2) - static_cast<double>(*s0));
                  double x[3];
                  x[0] = p0[0] + t * (p2[0] - p0[0]);
                  x[1] = p0[1] + t * (p2[1] - p0[1]);
                  x[2] = p0[2] + t * (p2[2] - p0[2]);
                  *(isect2Ptr + 1) = newPts->InsertNextPoint(x);
                  double grad[3];
                  double norm[3];
                  VTK_CSP3PA(i, j + 1, k, s2, p2, grad, norm);
                  outPD->InterpolateEdge(inPD, *(isect2Ptr + 1), edgePtId, edgePtId + incY, t);
                }
              }
            }
            if (k < ZMax)
            {
              auto p3 = (inPtPtrX + incZ * 3);
              auto s3 = (inPtrX + incZ);
              int v3 = (*s3 < value ? 0 : 1);
              if (v0 ^ v3)
              {
                // watch for degen points
                if (*s0 == value)
                {
                  if (*isect2Ptr > -1)
                  {
                    *(isect2Ptr + 2) = *isect2Ptr;
                  }
                  else if (*(isect2Ptr + 1) > -1)
                  {
                    *(isect2Ptr + 2) = *(isect2Ptr + 1);
                  }
                  else if (i > XMin && *(isect2Ptr - 3) > -1)
                  {
                    *(isect2Ptr + 2) = *(isect2Ptr - 3);
                  }
                  else if (j > YMin && *(isect2Ptr - yisectstep + 1) > -1)
                  {
                    *(isect2Ptr + 2) = *(isect2Ptr - yisectstep + 1);
                  }
                  else if (k > ZMin && *(isect1Ptr + 2) > -1)
                  {
                    *(isect2Ptr + 2) = *(isect1Ptr + 2);
                  }
                }
                if (*(isect2Ptr + 2) == -1)
                {
                  double t = (value - static_cast<double>(*s0)) /
                    (static_cast<double>(*s3) - static_cast<double>(*s0));
                  double x[3];
                  x[0] = p0[0] + t * (p3[0] - p0[0]);
                  x[1] = p0[1] + t * (p3[1] - p0[1]);
                  x[2] = p0[2] + t * (p3[2] - p0[2]);
                  *(isect2Ptr + 2) = newPts->InsertNextPoint(x);
                  double grad[3];
                  double norm[3];
                  VTK_CSP3PA(i, j, k + 1, s3, p3, grad, norm);
                  outPD->InterpolateEdge(inPD, *(isect2Ptr + 2), edgePtId, edgePtId + incZ, t);
                }
              }
            }

            // To keep track of ids for interpolating attributes.
            ++edgePtId;

            // now add any polys that need to be added
            // basically look at the isect values,
            // form an index and lookup the polys
            if (j > YMin && i < XMax && k > ZMin)
            {
              int idx = (v0 ? 4096 : 0);
              idx = idx + (*(isect1Ptr - yisectstep) > -1 ? 2048 : 0);
              idx = idx + (*(isect1Ptr - yisectstep + 1) > -1 ? 1024 : 0);
              idx = idx + (*(isect1Ptr - yisectstep + 2) > -1 ? 512 : 0);
              idx = idx + (*(isect1Ptr - yisectstep + 4) > -1 ? 256 : 0);
              idx = idx + (*(isect1Ptr - yisectstep + 5) > -1 ? 128 : 0);
              idx = idx + (*(isect1Ptr) > -1 ? 64 : 0);
              idx = idx + (*(isect1Ptr + 2) > -1 ? 32 : 0);
              idx = idx + (*(isect1Ptr + 5) > -1 ? 16 : 0);
              idx = idx + (*(isect2Ptr - yisectstep) > -1 ? 8 : 0);
              idx = idx + (*(isect2Ptr - yisectstep + 1) > -1 ? 4 : 0);
              idx = idx + (*(isect2Ptr - yisectstep + 4) > -1 ? 2 : 0);
              idx = idx + (*(isect2Ptr) > -1 ? 1 : 0);

              int* tablePtr =
                VTK_SYNCHRONIZED_TEMPLATES_3D_TABLE_2 + VTK_SYNCHRONIZED_TEMPLATES_3D_TABLE_1[idx];
              // to protect data against multiple threads
              if (isCellVisible(inCellId))
              {
                if (!outputTriangles)
                {
                  polyBuilder.Reset();
                }
                while (*tablePtr != -1)
                {
                  vtkIdType ptIds[3];
                  ptIds[0] = *(isect1Ptr + offsets[*tablePtr]);
                  tablePtr++;
                  ptIds[1] = *(isect1Ptr + offsets[*tablePtr]);
                  tablePtr++;
                  ptIds[2] = *(isect1Ptr + offsets[*tablePtr]);
                  tablePtr++;
                  if (ptIds[0] != ptIds[1] && ptIds[0] != ptIds[2] && ptIds[1] != ptIds[2])
                  {
                    if (outputTriangles)
                    {
                      vtkIdType outCellId = newPolys->InsertNextCell(3, ptIds);
                      outCD->CopyData(inCD, inCellId, outCellId);
                    }
                    else
                    {
                      polyBuilder.InsertTriangle(ptIds);
                    }
                  }
                }
                if (!outputTriangles)
                {
                  polyBuilder.GetPolygons(polys);
                  int nPolys = polys->GetNumberOfItems();
                  for (int polyId = 0; polyId < nPolys; ++polyId)
                  {
                    vtkIdList* poly = polys->GetItem(polyId);
                    if (poly->GetNumberOfIds() != 0)
                    {
                      vtkIdType outCellId = newPolys->InsertNextCell(poly);
                      outCD->CopyData(inCD, inCellId, outCellId);
                    }
                    poly->Delete();
                  }
                  polys->RemoveAllItems();
                }
              }
            }
            inPtPtrX += 3;
            ++inPtrX;
            isect2Ptr += 3;
            isect1Ptr += 3;
          }
          inPtPtrY += 3 * incY;
          inPtrY += incY;
        }
        inPtPtrZ += 3 * incZ;
        inPtrZ += incZ;
      }
    }

    if (newScalars)
    {
      newScalars->SetName(inScalars->GetName());
      int idx = output->GetPointData()->AddArray(newScalars);
      output->GetPointData()->SetActiveAttribute(idx, vtkDataSetAttributes::SCALARS);
    }
    if (newGradients)
    {
      output->GetPointData()->SetVectors(newGradients);
    }
    if (newNormals)
    {
      output->GetPointData()->SetNormals(newNormals);
    }
  }
};

//------------------------------------------------------------------------------
// Contouring filter specialized for images (or slices from images)
void vtkGridSynchronizedTemplates3D::ThreadedExecute(
  vtkStructuredGrid* input, vtkInformationVector** inputVector, vtkInformation* outInfo)
{
  vtkInformation* inInfo = inputVector[0]->GetInformationObject(0);

  int exExt[6];
  inInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_EXTENT(), exExt);
  const int* inExt = input->GetExtent();
  for (int i = 0; i < 3; i++)
  {
    exExt[2 * i] = std::max(inExt[2 * i], exExt[2 * i]);
    exExt[2 * i + 1] = std::min(inExt[2 * i + 1], exExt[2 * i + 1]);
  }

  vtkDebugMacro(<< "Executing 3D structured contour");

  vtkDataArray* inScalars = this->GetInputArrayToProcess(0, inputVector);
  if (inScalars == nullptr)
  {
    vtkErrorMacro(<< "Scalars must be defined for contouring");
    return;
  }

  if (input->GetDataDimension() != 3)
  {
    vtkErrorMacro(<< "3D structured contours requires 3D data");
    return;
  }

  //
  // Check dimensionality of data and get appropriate form
  //
  vtkIdType dataSize = static_cast<vtkIdType>(exExt[1] - exExt[0] + 1) * (exExt[3] - exExt[2] + 1) *
    (exExt[5] - exExt[4] + 1);

  vtkPolyData* output = vtkPolyData::SafeDownCast(outInfo->Get(vtkDataObject::DATA_OBJECT()));

  //
  // Check data type and execute appropriate function
  //
  if (inScalars->GetNumberOfComponents() == 1)
  {
    using Dispatcher =
      vtkArrayDispatch::Dispatch2ByArray<vtkArrayDispatch::PointArrays, vtkArrayDispatch::Arrays>;
    ContourGridFunctor<1> functor;
    if (!Dispatcher::Execute(input->GetPoints()->GetData(), inScalars, functor, this, exExt, input,
          output, inScalars, this->GenerateTriangles != 0))
    {
      functor(input->GetPoints()->GetData(), inScalars, this, exExt, input, output, inScalars,
        this->GenerateTriangles != 0);
    }
  }
  else // multiple components - have to convert
  {
    vtkNew<vtkDoubleArray> image;
    image->SetNumberOfComponents(inScalars->GetNumberOfComponents());
    image->ReserveTuples(dataSize);
    inScalars->GetTuples(0, dataSize, image);
    using Dispatcher = vtkArrayDispatch::DispatchByArray<vtkArrayDispatch::PointArrays>;
    ContourGridFunctor<vtk::detail::DynamicTupleSize> functor;
    if (!Dispatcher::Execute(input->GetPoints()->GetData(), functor, inScalars, this, exExt, input,
          output, inScalars, this->GenerateTriangles != 0))
    {
      functor(input->GetPoints()->GetData(), inScalars, this, exExt, input, output, inScalars,
        this->GenerateTriangles != 0);
    }
  }

  // Some useful debugging information
  vtkDebugMacro(<< "Produced: " << output->GetNumberOfPoints() << " points, "
                << output->GetNumberOfCells() << " cells");

  // Lets set the name of the scalars here.
  if (this->ComputeScalars)
  {
    vtkDataArray* outScalars = output->GetPointData()->GetScalars();
    outScalars->SetName(inScalars->GetName());
  }
}

//------------------------------------------------------------------------------
int vtkGridSynchronizedTemplates3D::RequestUpdateExtent(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  // These require extra ghost levels
  if (this->ComputeGradients || this->ComputeNormals)
  {
    vtkInformation* inInfo = inputVector[0]->GetInformationObject(0);
    vtkInformation* outInfo = outputVector->GetInformationObject(0);

    int ghostLevels =
      outInfo->Get(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_GHOST_LEVELS());
    inInfo->Set(vtkStreamingDemandDrivenPipeline::UPDATE_NUMBER_OF_GHOST_LEVELS(), ghostLevels + 1);
  }

  return 1;
}

//------------------------------------------------------------------------------
int vtkGridSynchronizedTemplates3D::FillInputPortInformation(int, vtkInformation* info)
{
  info->Set(vtkAlgorithm::INPUT_REQUIRED_DATA_TYPE(), "vtkStructuredGrid");
  return 1;
}

//------------------------------------------------------------------------------
void vtkGridSynchronizedTemplates3D::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);

  this->ContourValues->PrintSelf(os, indent.GetNextIndent());

  os << indent << "Compute Normals: " << (this->ComputeNormals ? "On\n" : "Off\n");
  os << indent << "Compute Gradients: " << (this->ComputeGradients ? "On\n" : "Off\n");
  os << indent << "Compute Scalars: " << (this->ComputeScalars ? "On\n" : "Off\n");

  os << indent << "Precision of the output points: " << this->OutputPointsPrecision << "\n";
}

//------------------------------------------------------------------------------
int vtkGridSynchronizedTemplates3D::RequestData(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  // get the info objects
  vtkInformation* inInfo = inputVector[0]->GetInformationObject(0);
  vtkInformation* outInfo = outputVector->GetInformationObject(0);

  // get the input and output
  vtkStructuredGrid* input =
    vtkStructuredGrid::SafeDownCast(inInfo->Get(vtkDataObject::DATA_OBJECT()));
  vtkPolyData* output = vtkPolyData::SafeDownCast(outInfo->Get(vtkDataObject::DATA_OBJECT()));

  // Make sure the attributes match the geometry.
  if (input->CheckAttributes())
  {
    return 1;
  }

  if (input->GetNumberOfPoints() == 0)
  {
    return 1;
  }

  // just call the threaded execute directly.
  this->ThreadedExecute(input, inputVector, outInfo);

  output->Squeeze();

  return 1;
}
VTK_ABI_NAMESPACE_END
