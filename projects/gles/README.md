# GLES

Spinning cube for the Nokia N-Gage, written in C against the SDK's OpenGL ES
1.0 (`libGLES_CM_NoE`) and EGL libraries.

All maths uses `ngage_real` from `<ngage/real.h>`: Q16.16 fixed point by
default, IEEE `float` with `-DNGAGE_FIXED_POINT=OFF`, from the same source.
The `GLR()` macro calls the matching OpenGL ES entry point (`glRotatex` or
`glRotatef`, ...), so values are passed to GL without conversion in both
modes, and the default build contains no floating-point code.

EGL draws into an `RWindow`, which is a C++ class of the window server API.
`src/ngage_window.cpp` creates that window without the application framework
and offers a small C interface (`src/ngage_window.h`): open the window, poll
key and focus events, yield, close. Everything else is in `src/main.c`.

Controls:

| key            | action                 |
|----------------|------------------------|
| joystick       | change rotation speed  |
| joystick push  | reset                  |
| 5              | pause/resume           |
| right soft / C | quit                   |

## Running it

OpenGL ES is not part of the N-Gage firmware. The run-time comes from Hybrid
Rasteroid 3.1 (`rasteroid/`, see the license there): the build copies
`libEGL.dll` and `libGLES_CM_NoE.dll` next to `gles.exe`, and on Windows
also creates `gles.sis`, which installs the program to `\System\Apps\gles\`
and the DLLs to `\System\Libs\`. Without the SIS, copy the DLLs to
`E:\System\Libs\` yourself, then start `gles.exe` from a file manager.

For the emulator, the build prepares an `emulator-card` containing these DLLs.
The Visual Studio and VS Code emulator launch entries pass that card to
`ngage-emu`. Configure and build before launching in Visual Studio.
