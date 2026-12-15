"""Python properties shared by all vtkCamera backends."""

from collections.abc import Mapping

from vtkmodules.vtkRenderingCore import vtkCamera


def _get_pose(camera):
    return camera.position, camera.focal_point, camera.view_up


def _set_pose(camera, pose):
    if isinstance(pose, Mapping):
        if pose.keys() != {"position", "focal_point", "view_up"}:
            raise ValueError("pose requires position, focal_point and view_up")
        pose = (pose["position"], pose["focal_point"], pose["view_up"])
    camera.SetPose(*pose)


# A renderer may create a wrapped C++ subclass through the object factory.
# A descriptor on the base type is inherited by those cameras as well.
vtkCamera.pose = property(
    _get_pose, _set_pose,
    doc="""Read the world-space (position, focal_point, view_up) tuple.
    Assign a three-vector sequence or a mapping with those three keys.""",
)
