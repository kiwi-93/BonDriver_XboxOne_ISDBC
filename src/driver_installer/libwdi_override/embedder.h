#pragma once

#if !defined(OPT_M32) && !defined(OPT_M64)
#error both 32 and 64 bit support have been disabled - check your config.h
#endif

#if defined(_MSC_VER)
#pragma warning(disable:6385)
#include "build64.h"
#if (defined(_WIN64) || defined(BUILD64)) && defined(OPT_M32)
#undef OPT_M32
#endif
#endif

#ifndef INSTALLER_PATH_64
#define INSTALLER_PATH_64 "."
#endif
#ifndef INSTALLER_PATH_32
#define INSTALLER_PATH_32 "."
#endif
#ifndef INSTALLER_PATH_ARM
#define INSTALLER_PATH_ARM "."
#endif
