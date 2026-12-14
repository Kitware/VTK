"""A camera pose is one observable change, including on factory-created cameras."""

from vtkmodules.test import Testing
from vtkmodules.vtkCommonCore import vtkCommand
from vtkmodules.vtkRenderingCore import vtkCamera, vtkRenderer


class TestCameraPose(Testing.vtkTest):
    def test_pose(self):
        first = ((4, 5, 6), (1, 2, 3), (0, 1, 0))
        second = ((1, 2, 3), (0, 2, 3), (0, 0, 1))
        camera = vtkCamera(parallel_projection=True, parallel_scale=9)
        camera.pose = first
        renderer = vtkRenderer()
        renderer.active_camera = camera
        saved = renderer.active_camera.pose
        self.assertEqual(saved, first)

        seen = []
        camera.AddObserver(vtkCommand.ModifiedEvent,
                           lambda obj, event: seen.append((obj.pose, obj.distance)))
        camera.SetPose(second[0], second[1], (0, 0, 2))
        self.assertEqual(seen, [(second, 1.0)])
        camera.pose = second
        self.assertEqual(len(seen), 1)
        renderer.active_camera.pose = saved
        self.assertEqual(camera.pose, first)
        self.assertEqual(len(seen), 2)
        self.assertEqual(camera.parallel_scale, 9)
        self.assertTrue(camera.parallel_projection)

    def test_named_pose(self):
        fields = dict(view_up=(0, 0, 1), position=(8, 4, 2), focal_point=(1, 2, 3))
        pose = (fields["position"], fields["focal_point"], fields["view_up"])
        named = vtkCamera()
        named.pose = fields
        self.assertEqual(named.pose, pose)
        camera = vtkRenderer().active_camera
        seen = []
        camera.AddObserver(vtkCommand.ModifiedEvent, lambda obj, event: seen.append(obj.pose))
        camera.pose = fields
        camera.pose = pose
        for malformed in ({"position": (1, 2, 3)}, dict(fields, up=(1, 0, 0))):
            with self.assertRaises(ValueError):
                camera.pose = malformed
            self.assertEqual(camera.pose, pose)
        self.assertEqual(seen, [pose])

    def test_view_up_and_invalid_pose(self):
        camera = vtkRenderer().active_camera
        camera.pose = ((3, 2, 1), (1, 0, 1), (1, 1, 1))
        saved = camera.pose
        mtime = camera.GetMTime()
        camera.pose = saved
        self.assertEqual(camera.GetMTime(), mtime)
        with self.assertRaises((TypeError, ValueError)):
            camera.pose = ((8, 2, 1), (3, 4), (2, 0, 1))
        self.assertEqual(camera.pose, saved)
        self.assertEqual(camera.GetMTime(), mtime)
        camera.SetPose(saved[0], saved[1], (0, 0, 0))
        self.assertEqual(camera.view_up, (0, 1, 0))
        with self.assertRaises(TypeError):
            vtkCamera(Zoom=2)


if __name__ == "__main__":
    Testing.main([(TestCameraPose, "test")])
