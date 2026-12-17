# Frozen renderer references

`ScreenFS-before-shared-sharpen.glsl` is the production `kScreenFS` fragment
shader extracted verbatim from `src/frontend/qt_sdl/main_shaders.h` before the
shared sharpening-kernel refactor, at source revision `2f6e2266`.

Copyright 2016–2026 melonDS team. Distributed under GPL-3.0-or-later, like its
source file; see the repository license. SHA256 of this extracted shader is
`8A7505223C288F64F65AFFA644403E3062329346579F39071A631DC6FCEE928D`.

The screen shader test executes this reference and the current production
shader with the same inputs. Keep the reference independent of implementation
refactors; changes require an explained behavior change and separate review.
