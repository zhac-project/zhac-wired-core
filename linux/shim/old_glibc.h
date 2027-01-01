// SPDX-FileCopyrightText: 2025-2026 Evgenij Cjura and project contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Included before every source file (CMakeLists.txt). glibc 2.38 has new versions of these functions that differ only in
// binary numbers ("0b1") and in errno; the old ones let the hub start on Debian 12 and Ubuntu 22.04 too.
#pragma once
#ifndef __ASSEMBLER__
#include <features.h>
#undef __GLIBC_USE_C2X_STRTOL
#define __GLIBC_USE_C2X_STRTOL 0
#undef __GLIBC_USE_C23_STRTOL
#define __GLIBC_USE_C23_STRTOL 0
#if defined(__x86_64__)
__asm__(".symver fmod,fmod@GLIBC_2.2.5\n.symver fmodf,fmodf@GLIBC_2.2.5");
#elif defined(__aarch64__)
__asm__(".symver fmod,fmod@GLIBC_2.17\n.symver fmodf,fmodf@GLIBC_2.17");
#endif
#endif
