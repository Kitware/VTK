# vtkPTSReader: Report an error for an invalid point line

vtkPTSReader now returns an error when a point line does not match the detected format. An invalid line used to abort inside the scan.
