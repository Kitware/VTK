## WebGPU windows that are not shown don't wait for the display

A WebGPU render window with `ShowWindow` off no longer presents its frames, so a
render no longer waits for the display's next refresh (about 8 ms at 120 Hz).
Its pixels are read from the offscreen image as before. It presents again once it
is shown.
