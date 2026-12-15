# Serialize more classes in VTK.wasm

VTK now serializes 92 more classes whose state is entirely reachable through
their public properties. You can create and drive these classes through the
VTK.wasm session API, and save and restore their state:

- Implicit functions such as `vtkSphere`, `vtkCone`, `vtkCylinder`, `vtkBox`,
  `vtkQuadric` and `vtkSuperquadric`.
- Imaging filters such as `vtkImageCast`, `vtkImageShiftScale`,
  `vtkExtractVOI`, `vtkImageResize`, the image pad filters and the color space
  converters in `ImagingColor`.
- Image interpolators `vtkImageSincInterpolator`,
  `vtkImageBSplineInterpolator` and `vtkGenericImageInterpolator`.
- Transforms `vtkLandmarkTransform` and `vtkIdentityTransform`.
- Algorithm base classes such as `vtkTableAlgorithm`, `vtkGraphAlgorithm` and
  `vtkTreeAlgorithm`, and the typed collections such as
  `vtkDataSetCollection`.
- Widgets and representations such as `vtkTextWidget`, `vtkCameraWidget`,
  `vtkLogoRepresentation` and the contour line interpolators.
- Rendering classes `vtkPolarAxesActor2D`, `vtkRadialGridActor2D`,
  `vtkVolumeOutlineSource` and `vtkPointSetToLabelHierarchy`.
