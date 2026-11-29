# Hybrid Rasteroid 3.1 run-time components

`libEGL.dll` and `libGLES_CM_NoE.dll` are the unmodified Series 60 (ARMI
UREL) run-time components of Hybrid Rasteroid 3.1, the OpenGL ES 1.0 and EGL
implementation that the SDK's `libEGL.lib` and `libGLES_CM_NoE.lib` import
libraries link against. They are not part of the N-Gage firmware and have to
be installed to `\System\Libs\` on the device together with the program.

They are distributed under Hybrid's end-user license (`license.txt`), not
under the toolchain's MIT license.
