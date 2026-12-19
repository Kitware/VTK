"""Python base class for WebGPU poly data mappers whose Slang setup is Python code, as
``vtkAlgorithm.VTKPythonAlgorithmBase`` is for algorithms."""

from vtkmodules.vtkCommonCore import vtkCommand
from vtkmodules.vtkRenderingWebGPU import vtkWebGPUPolyDataMapper


def _request_slang(mapper, event):
    # The mapper is the caller: an observer that held the mapper itself would keep it
    # alive through its own observer.
    mapper.RequestSlang(mapper.GetCurrentRenderer(), mapper.GetCurrentActor())


class VTKPythonMapperBase(vtkWebGPUPolyDataMapper):
    """A WebGPU poly data mapper that decides in Python how its input is drawn.

    Before each frame binds its Slang resources the mapper brings its input up to date
    and calls ``RequestSlang(renderer, actor)`` (it observes the mapper's
    ``UpdateShaderEvent``), which sets up the mapper's own Slang customization
    (``SetSlangShaderProperty``: module, specializations, buffers, uniforms) from
    ``self.GetInput()``. For example::

        class FieldColorMapper(VTKPythonMapperBase):
            def __init__(self, **kwargs):
                super().__init__(**kwargs)
                self.SetSlangShaderProperty(vtkWebGPUShaderProperty())

            def RequestSlang(self, renderer, actor):
                data = self.GetInput()
                ...   # the module and buffers from data

    The C++ object is a plain ``vtkWebGPUPolyDataMapper``: the state ``RequestSlang``
    leaves is what a renderer without Python draws.
    """

    def __init__(self, **kwargs):
        super().__init__(**kwargs)
        self.AddObserver(vtkCommand.UpdateShaderEvent, _request_slang)

    def RequestSlang(self, renderer, actor):
        """Overridden by subclasses: set up the Slang customization from the input."""
