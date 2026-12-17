## Create a default opacity function for volume rendering

`vtkOpacityTransferFunctionInitializer` creates a 1D opacity transfer function from the histogram of a volume's scalar values. You no longer have to start from a linear ramp, which often buries the interesting parts of a volume under its background!

`Create1D()` smooths the histogram and splits the scalar range into tents. A tent is transparent at both ends and peaks in between. Rarer scalar values are more opaque, so common values such as air fade away while rare ones such as bones and blood vessels jump out.

```python
from vtkmodules.vtkFiltersStatistics import vtkExtractHistogram
from vtkmodules.vtkRenderingVolume import vtkOpacityTransferFunctionInitializer

scalars = image.GetPointData().GetScalars()
histogram = vtkExtractHistogram(bin_count=128)
histogram.SetInputData(image)
histogram.SetInputArrayToProcess(0, 0, 0, 0, scalars.GetName())
histogram.Update()
table = histogram.GetOutput()

initializer = vtkOpacityTransferFunctionInitializer()
opacity = initializer.Create1D(
    table.GetColumnByName("bin_values"), table.GetColumnByName("bin_extents")
)
volume_property.SetScalarOpacity(opacity)
```

There are few settings you can control. See the C++ documentation in the `vtkOpacityTransferFunctionInitializer.h` header file.

The images below compare a linear ramp against the one created with `vtkOpacityTransferFunctionInitializer::Create1D()` using the default settings.

1. Blood vessels, hidden by a linear ramp and visible with the new function

![Blood vessels, hidden by a linear ramp and visible with the new function](vertebra.png)

2. Arteries at the base of the brain

![Arteries at the base of the brain](mrt_angio.png)

3. CT scan of a lobster, with its claws and tail visible

![CT scan of a lobster, with its claws and tail visible](lobster.png)

4. CT scan of a torso, with the spine, ribs and pelvis visible

![CT scan of a torso, with the spine, ribs and pelvis visible](prone.png)

5. MRI scan of a head, with the ventricles of the brain visible

![MRI scan of a head, with the ventricles of the brain visible](mri_ventricles.png)
