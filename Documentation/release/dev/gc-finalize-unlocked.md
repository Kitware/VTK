## The garbage collector no longer deadlocks Python threads

`vtkGarbageCollector::Collect` holds a global mutex while it looks for reference
cycles. It used to delete the objects it collected with that mutex still held,
which runs their finalizers: `DeleteEvent` observers and the callbacks of Python
wrappers VTK keeps alive. Python code run there gives the GIL to other threads, as
all Python code does every switch interval. A thread that then dropped or made an
object taking part in garbage collection (an algorithm, an executive, an
information object, a point set, a collection) waited for the mutex while holding
the GIL, and the collecting thread waited for the GIL: both stopped for good. Two
Python threads using VTK objects could hang this way within seconds.

The collector now finds and disconnects the garbage under the mutex, clears the
weak references to it, and deletes it after releasing the mutex, so finalizers run
with no lock of the collector's held.
