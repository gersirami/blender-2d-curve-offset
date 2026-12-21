# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Clipper2 (https://github.com/AngusJohnson/Clipper2) - Boost Software License 1.0.
# Provides 2D polygon offset (ClipperOffset) used by the "Offset Curve" geometry node.

set(INC
  PUBLIC include
)

set(INC_SYS
)

set(SRC
  src/clipper.engine.cpp
  src/clipper.offset.cpp
  src/clipper.rectclip.cpp
)

set(LIB
)

blender_add_lib(extern_clipper2 "${SRC}" "${INC}" "${INC_SYS}" "${LIB}")
add_library(bf::extern::clipper2 ALIAS extern_clipper2)

# Third-party code: keep the build clean of conversion / signed-compare noise (harmless on
# other compilers where these switches are ignored).
if(MSVC)
  target_compile_options(
    extern_clipper2 PRIVATE
    "/wd4244" # conversion, possible loss of data
    "/wd4018" # '<': signed/unsigned mismatch
    "/wd4267" # 'initializing': conversion from 'size_t' to smaller type
    "/wd4715" # not all control paths return a value
    "/wd4838" # conversion from pointer to pointer of different sign
  )
endif()
