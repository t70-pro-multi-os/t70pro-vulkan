/*
 * Copyright © 2026 lexia lim
 * SPDX-License-Identifier: MIT
 */

#ifndef WRAPPER_HYBRIS_H
#define WRAPPER_HYBRIS_H

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* The Android headers (android-headers-30) expect bionic's sys/cdefs.h. */
#ifndef __ANDROID_API__
#define __ANDROID_API__ 30
#endif
#ifndef __INTRODUCED_IN
#define __INTRODUCED_IN(api)
#endif

#include <android/hardware_buffer.h>
#include <vndk/hardware_buffer.h>

/* Call before the first hybris_dlopen(); see wrapper_hybris.c. */
void wrapper_hybris_prepare(void);

#endif
