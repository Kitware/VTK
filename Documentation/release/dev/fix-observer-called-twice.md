# Events call each observer at most once

Since VTK 9.6, an event could call an observer twice, or even endlessly, if a
callback removed an observer of the same object. This is now fixed.
