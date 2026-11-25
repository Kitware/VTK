## Add text, wait, progress, and not-allowed cursors

VTK now provides cursor shapes for text input, waiting, progress, and disallowed interaction.

`VTK_CURSOR_IBEAM`, `VTK_CURSOR_WAIT`, `VTK_CURSOR_PROGRESS`, and `VTK_CURSOR_NOTALLOWED` follow `VTK_CURSOR_CUSTOM`. Existing cursor numbers are unchanged.

On X11, the I-beam uses `XC_xterm`, wait and progress use `XC_watch`, and the not-allowed cursor uses `XC_X_cursor`. Windows uses `IDC_IBEAM`, `IDC_WAIT`, `IDC_APPSTARTING`, and `IDC_NO`. macOS uses `IBeamCursor` and `operationNotAllowedCursor`. Wait and progress stay on the arrow cursor there. Qt uses `IBeamCursor`, `WaitCursor`, `BusyCursor`, and `ForbiddenCursor`.
