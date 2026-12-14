# Fix clamping of 2D rubberband selection rectangle

Correct bug introduced in 58ba929f that led to bottom edge of rectangle drawn
for 2D rubberband selector was always at the bottom of the window.
