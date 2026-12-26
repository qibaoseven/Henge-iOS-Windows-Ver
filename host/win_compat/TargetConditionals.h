/* Windows (arm64) shim: the engine's host code only asks TARGET_OS_IPHONE / TARGET_OS_OSX. */
#pragma once
#define TARGET_OS_IPHONE 0
#define TARGET_OS_OSX 0
#define TARGET_OS_MAC 0
#define TARGET_OS_SIMULATOR 0
#define TARGET_OS_WIN32 1
#define TARGET_CPU_ARM64 0
