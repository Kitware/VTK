"""Python base class for WebGPU volume mappers whose picture is rendered by
Python code (see vtkWebGPUExternalVolumeMapper)."""

from vtkmodules.vtkCommonCore import vtkCommand
from vtkmodules.vtkRenderingVolumeWebGPU import vtkWebGPUExternalVolumeMapper


def _render_image(mapper, event):
    # The mapper is the caller: an observer that held the mapper itself would keep it
    # alive through its own observer.
    mapper.RenderImage(mapper.GetCurrentRenderer(), mapper.GetCurrentVolume())


class VTKPythonWebGPUVolumeMapperBase(vtkWebGPUExternalVolumeMapper):
    """Subclass and override RenderImage(renderer, volume): render the volume as the
    renderer's camera sees it and hand the picture to SetImage().

        class Fog(VTKPythonWebGPUVolumeMapperBase):
            def RenderImage(self, renderer, volume):
                w, h = self.GetDepthSize()
                depth = numpy.asarray(self.GetDepth()).reshape(h, w)  # bottom row first
                rgba = ...                       # (h, w, 4) float32, premultiplied
                self.SetImage(vtkFloatArray(rgba.reshape(-1, 4)), w, h)

        volume = vtkVolume(mapper=Fog())
        renderer.AddVolume(volume)
    """

    def __init__(self, **kwargs):
        super().__init__(**kwargs)
        self.AddObserver(vtkCommand.RenderEvent, _render_image)

    def RenderImage(self, renderer, volume):
        """Overridden by subclasses: render the picture and call SetImage()."""
