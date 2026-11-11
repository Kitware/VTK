// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause
// VTK_DEPRECATED_IN_9_8_0()
#define VTK_DEPRECATION_LEVEL 0
#include "vtkEnSightMasterServerReader.h"

#include "vtkInformation.h"
#include "vtkInformationVector.h"
#include "vtkObjectFactory.h"
#include "vtkStringScanner.h"

#include "vtksys/FStream.hxx"

#include <string>

#include <iostream>

//------------------------------------------------------------------------------
VTK_ABI_NAMESPACE_BEGIN
vtkStandardNewMacro(vtkEnSightMasterServerReader);

static int vtkEnSightMasterServerReaderStartsWith(const char* str1, const char* str2)
{
  if (!str1 || !str2 || strlen(str1) < strlen(str2))
  {
    return 0;
  }
  return !strncmp(str1, str2, strlen(str2));
}

//------------------------------------------------------------------------------
vtkEnSightMasterServerReader::vtkEnSightMasterServerReader()
{
  this->PieceCaseFileName = nullptr;
  this->MaxNumberOfPieces = 0;
  this->CurrentPiece = -1;
}

//------------------------------------------------------------------------------
vtkEnSightMasterServerReader::~vtkEnSightMasterServerReader()
{
  this->SetPieceCaseFileName(nullptr);
}

//------------------------------------------------------------------------------
int vtkEnSightMasterServerReader::RequestData(
  vtkInformation* request, vtkInformationVector** inputVector, vtkInformationVector* outputVector)
{
  if (!this->MaxNumberOfPieces)
  {
    vtkErrorMacro("No pieces to read");
    return 0;
  }

  if (this->CurrentPiece < 0 || this->CurrentPiece >= this->MaxNumberOfPieces)
  {
    vtkErrorMacro("Current piece has to be set before reading the file");
    return 0;
  }
  if (this->DetermineFileName(this->CurrentPiece) != VTK_OK)
  {
    vtkErrorMacro("Cannot update piece: " << this->CurrentPiece);
    return 0;
  }
  if (!this->Reader)
  {
    this->Reader = vtkGenericEnSightReader::New();
  }
  this->Reader->SetCaseFileName(this->PieceCaseFileName);
  if (!this->Reader->GetFilePath())
  {
    this->Reader->SetFilePath(this->GetFilePath());
  }
  return this->Superclass::RequestData(request, inputVector, outputVector);
}

//------------------------------------------------------------------------------
int vtkEnSightMasterServerReader::RequestInformation(vtkInformation* vtkNotUsed(request),
  vtkInformationVector** vtkNotUsed(inputVector), vtkInformationVector* vtkNotUsed(outputVector))
{
  if (this->DetermineFileName(-1) != VTK_OK)
  {
    vtkErrorMacro("Problem parsing the case file");
    return 0;
  }
  return 1;
}

//------------------------------------------------------------------------------
int vtkEnSightMasterServerReader::DetermineFileName(int piece)
{
  if (!this->CaseFileName)
  {
    vtkErrorMacro("A case file name must be specified.");
    return VTK_ERROR;
  }
  std::string sfilename;
  if (this->FilePath)
  {
    sfilename = this->FilePath;
    if (sfilename.at(sfilename.length() - 1) != '/')
    {
      sfilename += "/";
    }
    sfilename += this->CaseFileName;
    vtkDebugMacro("full path to case file: " << sfilename);
  }
  else
  {
    sfilename = this->CaseFileName;
  }

  this->IS = new vtksys::ifstream(sfilename.c_str(), ios::in);
  if (this->IS->fail())
  {
    vtkErrorMacro("Unable to open file: " << sfilename);
    delete this->IS;
    this->IS = nullptr;
    return 0;
  }

  char result[1024];

  int servers = 0;
  int numberservers = 0;
  int currentserver = 0;

  while (this->ReadNextDataLine(result))
  {
    if (strcmp(result, "FORMAT") == 0)
    {
      // Format
    }
    else if (strcmp(result, "SERVERS") == 0)
    {
      servers = 1;
    }
    else if (servers && vtkEnSightMasterServerReaderStartsWith(result, "number of servers:"))
    {
      auto resultServers = vtk::scan<int>(std::string_view(result), "number of servers: {:d}");
      numberservers = resultServers->value();
      if (!numberservers)
      {
        vtkErrorMacro("The case file is corrupted");
        break;
      }
    }
    else if (servers && vtkEnSightMasterServerReaderStartsWith(result, "casefile:"))
    {
      if (currentserver == piece)
      {
        auto filename =
          std::move(vtk::scan<std::string>(std::string_view(result), "casefile: {:s}")->value());
        if (filename[0] == 0)
        {
          vtkErrorMacro("Problem parsing file name from: " << result);
          return VTK_ERROR;
        }
        this->SetPieceCaseFileName(filename.c_str());
        break;
      }
      currentserver++;
    }
  }
  if (piece == -1 && currentserver != numberservers)
  {
    // std::cout << "Number of servers (" << numberservers
    // << ") is not equal to the actual number of servers ("
    // << currentserver << ")" << endl;
    return VTK_ERROR;
  }

  this->MaxNumberOfPieces = numberservers;
  delete this->IS;
  this->IS = nullptr;
  return VTK_OK;
}

//------------------------------------------------------------------------------
int vtkEnSightMasterServerReader::CanReadFile(const char* fname)
{
  // We may have to read quite a few lines of the file to do this test
  // for real.  Just check the extension.
  size_t len = strlen(fname);
  if ((len >= 4) && (strcmp(fname + len - 4, ".sos") == 0))
  {
    return 1;
  }
  else if ((len >= 5) && (strcmp(fname + len - 5, ".case") == 0))
  {
    return 1;
  }
  return 0;
}

//------------------------------------------------------------------------------
void vtkEnSightMasterServerReader::PrintSelf(ostream& os, vtkIndent indent)
{
  this->Superclass::PrintSelf(os, indent);
  os << indent << "Current piece: " << this->CurrentPiece << endl;
  os << indent
     << "Piece Case File name: " << (this->PieceCaseFileName ? this->PieceCaseFileName : "<none>")
     << endl;
  os << indent << "Maximum number of pieces: " << this->MaxNumberOfPieces << endl;
}
VTK_ABI_NAMESPACE_END
