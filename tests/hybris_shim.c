/* Offline harness only: a stand-in libhybris-common.so.1 whose hybris_dl*()
 * are glibc's dl*(), so the T70 wrapper ICD can load a glibc "Android
 * libvulkan" (fake_android_vulkan.c) instead of bionic libraries.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dlfcn.h>
void *hybris_dlopen(const char *f, int fl) { return dlopen(f, fl); }
void *hybris_dlsym(void *h, const char *s) { return dlsym(h, s); }
const char *hybris_dlerror(void) { return dlerror(); }
int hybris_dlclose(void *h) { return dlclose(h); }
