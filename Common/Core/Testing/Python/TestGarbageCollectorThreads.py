"""Python run by the garbage collector must not deadlock another thread.

vtkGarbageCollector::Collect holds a global mutex while it collects. If it ran the
collected objects' finalizers (a DeleteEvent observer, here in Python) with that mutex
held, the Python code would give the GIL to another thread at its next switch, and a
thread holding the GIL that drops a collected object waits for the mutex: neither could
go on. The collector deletes what it collected after releasing the mutex.

The two threads run in a subprocess, so that a deadlock fails the test on a timeout
rather than hanging it.
"""

import os
import shutil
import subprocess
import sys
import textwrap

from vtkmodules.test import Testing

WORKLOAD = textwrap.dedent("""
    import sys
    import threading
    import time

    from vtkmodules.vtkCommonCore import vtkCollection, vtkCommand

    stop = threading.Event()

    def on_delete(*_):
        # Python inside the collection, long enough to give the GIL away.
        t = time.perf_counter()
        while time.perf_counter() - t < 0.002:
            pass

    def drops_cycles():
        # A collection holding itself is a reference cycle: dropping it starts a
        # collection, which deletes it and runs its DeleteEvent observer.
        while not stop.is_set():
            c = vtkCollection()
            c.AddItem(c)
            c.AddObserver(vtkCommand.DeleteEvent, on_delete)
            del c

    def drops_held():
        # Dropping a collection another one holds starts a collection check, which
        # takes the collector's mutex, with the GIL held.
        while not stop.is_set():
            outer, inner = vtkCollection(), vtkCollection()
            outer.AddItem(inner)
            del inner
            del outer

    threads = [threading.Thread(target=drops_cycles), threading.Thread(target=drops_held)]
    for t in threads:
        t.start()
    time.sleep(float(sys.argv[1]))
    stop.set()
    for t in threads:
        t.join()
    print("done")
""")


class TestGarbageCollectorThreads(Testing.vtkTest):
    def testPythonFinalizersDoNotDeadlock(self):
        # Under vtkpython, sys.executable usually names a file that does not exist (only
        # a macOS framework Python resolves it to a real interpreter). Fall back to
        # whatever launched this process, vtkpython included.
        candidates = [sys.executable] + getattr(sys, "orig_argv", [])[:1]
        interpreter = next(filter(None, map(shutil.which, candidates)), None)
        if interpreter is None:
            self.skipTest("cannot find an interpreter to run the threads with")
        # VTK may be on sys.path only because vtkpython put it there: give the
        # subprocess this process's path.
        env = dict(os.environ, PYTHONPATH=os.pathsep.join(p for p in sys.path if p))
        try:
            done = subprocess.run([interpreter, "-c", WORKLOAD, "3"], capture_output=True,
                                  text=True, timeout=60, env=env)
        except subprocess.TimeoutExpired:
            self.fail("two threads dropping collected objects deadlocked")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(done.stdout.strip(), "done")


if __name__ == "__main__":
    Testing.main([(TestGarbageCollectorThreads, "test")])
