/*
 * Copyright © 2026 t70 port
 * SPDX-License-Identifier: MIT
 *
 * The wrapper runs in a glibc process (Ubuntu Touch on Halium) and loads the
 * Android Vulkan stack through libhybris. The few AHardwareBuffer calls the
 * wrapper, the Vulkan runtime and the common WSI code make go to Android's
 * libnativewindow.so, loaded the same way. They are hidden symbols of this
 * ICD, so they never clash with another library's AHardwareBuffer_*.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <dlfcn.h>

#include <hybris/common/dlfcn.h>

#include "wrapper_hybris.h"

/* libhybris-common's LINKER_PLUGIN_DIR on Ubuntu arm64. */
#define HYBRIS_LINKER_PLUGINS "/usr/lib/aarch64-linux-gnu/libhybris/linker"
#define HOST_ROOT "/run/host"

static pthread_once_t prepare_once = PTHREAD_ONCE_INIT;

/*
 * Steam starts games in a pressure-vessel container (Steam Linux Runtime)
 * whose /usr is the runtime's; the host's /usr is at /run/host/usr.
 * pressure-vessel imports this ICD and the libraries it links against, but
 * not libhybris's linker plugins, which libhybris-common dlopen()s from its
 * build-time directory on the first hybris_dlopen(). Point libhybris at the
 * host's copy. The Android trees the plugin then reads (/system, /vendor,
 * /apex, /linkerconfig) are shared into the container by the t70-steam
 * launcher (PRESSURE_VESSEL_FILESYSTEMS_RO).
 */
static void
prepare(void)
{
   if (getenv("HYBRIS_LINKER_DIR") || access(HYBRIS_LINKER_PLUGINS, F_OK) == 0)
      return;
   if (access(HOST_ROOT HYBRIS_LINKER_PLUGINS, F_OK) == 0)
      setenv("HYBRIS_LINKER_DIR", HOST_ROOT HYBRIS_LINKER_PLUGINS, 0);
}

void
wrapper_hybris_prepare(void)
{
   pthread_once(&prepare_once, prepare);
}

static struct {
   void *handle;
   int (*allocate)(const AHardwareBuffer_Desc *, AHardwareBuffer **);
   void (*acquire)(AHardwareBuffer *);
   void (*release)(AHardwareBuffer *);
   void (*describe)(const AHardwareBuffer *, AHardwareBuffer_Desc *);
   const native_handle_t *(*get_native_handle)(const AHardwareBuffer *);
   int (*send_handle_to_unix_socket)(const AHardwareBuffer *, int);
} nw;

static pthread_once_t nw_once = PTHREAD_ONCE_INIT;

static void
nw_load(void)
{
   wrapper_hybris_prepare();
   nw.handle = hybris_dlopen("libnativewindow.so", RTLD_NOW);
   if (!nw.handle) {
      fprintf(stderr, "wrapper: libnativewindow.so: %s\n", hybris_dlerror());
      return;
   }
   nw.allocate = hybris_dlsym(nw.handle, "AHardwareBuffer_allocate");
   nw.acquire = hybris_dlsym(nw.handle, "AHardwareBuffer_acquire");
   nw.release = hybris_dlsym(nw.handle, "AHardwareBuffer_release");
   nw.describe = hybris_dlsym(nw.handle, "AHardwareBuffer_describe");
   nw.get_native_handle =
      hybris_dlsym(nw.handle, "AHardwareBuffer_getNativeHandle");
   nw.send_handle_to_unix_socket =
      hybris_dlsym(nw.handle, "AHardwareBuffer_sendHandleToUnixSocket");
}

static bool
nw_ready(void)
{
   pthread_once(&nw_once, nw_load);
   return nw.handle != NULL;
}

int
AHardwareBuffer_allocate(const AHardwareBuffer_Desc *desc,
                         AHardwareBuffer **out)
{
   if (!nw_ready() || !nw.allocate)
      return -1;
   return nw.allocate(desc, out);
}

void
AHardwareBuffer_acquire(AHardwareBuffer *buffer)
{
   if (nw_ready() && nw.acquire)
      nw.acquire(buffer);
}

void
AHardwareBuffer_release(AHardwareBuffer *buffer)
{
   if (nw_ready() && nw.release)
      nw.release(buffer);
}

void
AHardwareBuffer_describe(const AHardwareBuffer *buffer,
                         AHardwareBuffer_Desc *desc)
{
   if (nw_ready() && nw.describe)
      nw.describe(buffer, desc);
}

const native_handle_t *
AHardwareBuffer_getNativeHandle(const AHardwareBuffer *buffer)
{
   if (!nw_ready() || !nw.get_native_handle)
      return NULL;
   return nw.get_native_handle(buffer);
}

int
AHardwareBuffer_sendHandleToUnixSocket(const AHardwareBuffer *buffer,
                                       int socket_fd)
{
   if (!nw_ready() || !nw.send_handle_to_unix_socket)
      return -1;
   return nw.send_handle_to_unix_socket(buffer, socket_fd);
}
