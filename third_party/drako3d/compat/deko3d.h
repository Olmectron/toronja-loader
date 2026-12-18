// 3ds-nx: drako3d keeps deko3d's API (DkDevice, dkCmdBufDraw...) under its own header name. port/switch/dkgl.cpp and banner_dk.cpp
// include <deko3d.h>; on the Switch 2 build (--backend drako3d) this folder comes first, so they get drako3d's.
#pragma once
#include <drako3d.h>
