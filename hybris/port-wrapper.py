#!/usr/bin/python3
"""Port the Termux Vulkan wrapper (Pipetto-crypto/mesa v0.0.2) to glibc + libhybris."""
import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])


def sub(path, old, new):
    p = root / path
    s = p.read_text()
    if old not in s:
        sys.exit(f"{path}: pattern not found: {old[:70]!r}")
    p.write_text(s.replace(old, new, 1))


w = "src/vulkan/wrapper/"

# glibc 2.43 has the C23 once_flag/call_once in <stdlib.h> (upstream Mesa fix).
sub("src/c11/threads.h",
    "typedef pthread_once_t  once_flag;\n#  define ONCE_FLAG_INIT PTHREAD_ONCE_INIT\n",
    "#ifndef __once_flag_defined\ntypedef pthread_once_t  once_flag;\n"
    "#  define ONCE_FLAG_INIT PTHREAD_ONCE_INIT\n#endif\n")
sub("src/c11/impl/threads_posix.c",
    "void\ncall_once(once_flag *flag, void (*func)(void))\n{\n    pthread_once(flag, func);\n}\n",
    "#ifndef __once_flag_defined\nvoid\ncall_once(once_flag *flag, void (*func)(void))\n"
    "{\n    pthread_once(flag, func);\n}\n#endif\n")

# libhybris provides what the Android stub libraries stood in for.
sub("meson.build",
    "with_android_stub = get_option('android-stub')\nif with_wrapper_vk\n  with_android_stub = true\nendif\n",
    "with_android_stub = get_option('android-stub')\n")

m = w + "meson.build"
sub(m, "adrenotools_dep = dependency(\n  'adrenotools',\n  allow_fallback: true,\n)\n", "")
sub(m, "  'graphicsenv_hook.cpp',\n", "  'wrapper_hybris.c',\n")
sub(m, "  adrenotools_dep,\n  dep_android,\n]", "  cc.find_library('hybris-common'),\n  dep_thread,\n]")
sub(m, "  gnu_symbol_visibility: 'hidden',\n  install: true,\n)",
    "  gnu_symbol_visibility: 'hidden',\n"
    "  link_args: [ld_args_bsymbolic, ld_args_gc_sections, '-Wl,-z,nodelete'],\n"
    "  install: true,\n)")

sub(w + "wrapper_private.h", '#include "adrenotools/driver.h"\n', '#include "wrapper_hybris.h"\n')

# Mesa's common WSI code chains Mesa-private structures into the
# VkImageCreateInfo, VkMemoryAllocateInfo and VkSubmitInfo it hands to the
# driver (sTypes 1000001002-1000001006: in VK_KHR_swapchain's range, unused by
# Khronos). Mesa drivers read them; the Android driver behind this wrapper is
# not a Mesa driver, and a pNext chain with structures it does not know is
# invalid usage. Only this ICD's own WSI code creates them, so the chains are
# ours to unlink from.
sub(w + "wrapper_private.h", '#include "wrapper_hybris.h"\n', '''#include "wrapper_hybris.h"

static inline void
wrapper_strip_mesa_wsi_structs(void *head)
{
   VkBaseOutStructure *prev = head;

   while (prev->pNext) {
      switch ((int)prev->pNext->sType) {
      case VK_STRUCTURE_TYPE_WSI_IMAGE_CREATE_INFO_MESA:
      case VK_STRUCTURE_TYPE_WSI_MEMORY_ALLOCATE_INFO_MESA:
      case VK_STRUCTURE_TYPE_WSI_SURFACE_SUPPORTED_COUNTERS_MESA:
      case VK_STRUCTURE_TYPE_WSI_MEMORY_SIGNAL_SUBMIT_INFO_MESA:
         prev->pNext = prev->pNext->pNext;
         break;
      default:
         prev = prev->pNext;
      }
   }
}
''')
d = w + "wrapper_device.c"
sub(d, "   VkImageCreateInfo create_info = *pCreateInfo;\n",
    "   VkImageCreateInfo create_info = *pCreateInfo;\n\n"
    "   wrapper_strip_mesa_wsi_structs(&create_info);\n")
p = root / d
s = p.read_text()
old = "      wrapper_submits[i] = pSubmits[i];\n"
if s.count(old) != 2:
    sys.exit(f"{d}: expected two submit copies")
p.write_text(s.replace(old, old + "      wrapper_strip_mesa_wsi_structs(&wrapper_submits[i]);\n"))
sub(w + "wrapper_device_memory.c",
    "   struct wrapper_device_memory *mem;\n   VkResult result;\n\n   VkMemoryPropertyFlags property_flags =",
    "   struct wrapper_device_memory *mem;\n   VkResult result;\n"
    "   VkMemoryAllocateInfo allocate_info_native = *pAllocateInfo;\n\n"
    "   wrapper_strip_mesa_wsi_structs(&allocate_info_native);\n"
    "   pAllocateInfo = &allocate_info_native;\n\n"
    "   VkMemoryPropertyFlags property_flags =")

# Load the Android Vulkan loader through libhybris.
i = w + "wrapper_instance.c"
sub(i, '#include "graphicsenv_hook.hpp"\n', "#include <hybris/common/dlfcn.h>\n")
p = root / i
s = p.read_text()
a = s.index("static void *get_vulkan_handle()")
b = s.index("static bool vulkan_library_init()")
s = s[:a] + '''static void *get_vulkan_handle()
{
   const char *path = getenv("WRAPPER_VULKAN_PATH");

   init_wrapper_logging();
   wrapper_hybris_prepare();

   return hybris_dlopen(path ? path : DEFAULT_VULKAN_PATH, RTLD_NOW | RTLD_LOCAL);
}


''' + s[b:]
a = s.index("static bool vulkan_library_init()")
b = s.index("static VkResult wrapper_vulkan_init()")
body = re.sub(r"\bdlsym\(", "hybris_dlsym(", s[a:b])
body = body.replace('fprintf(stderr, "%s", dlerror());',
                    'fprintf(stderr, "wrapper: %s\\n", hybris_dlerror());')
p.write_text(s[:a] + body + s[b:])

sub(w + "wrapper_device_memory.c",
    "#include <android/hardware_buffer.h>\n#include <vndk/hardware_buffer.h>\n", "#include <fcntl.h>\n")

# Xwayland on Halium has no DRI3 and Mir cannot import these buffers, so
# present through the CPU path unless WRAPPER_HW_WSI=1.
pd = w + "wrapper_physical_device.c"
sub(pd, "NULL, &(struct wsi_device_options){});",
    "NULL, &(struct wsi_device_options){\n"
    "                                  .sw_device = !debug_get_bool_option(\"WRAPPER_HW_WSI\", false),\n"
    "                               });")
sub(pd, '#include "util/os_misc.h"\n', '#include "util/os_misc.h"\n#include "util/u_debug.h"\n')
# timespec_sub_saturate() is declared in util/timespec.h (Termux 0003).
sub("src/loader/loader_wayland_helper.c", '#include "util/perf/cpu_trace.h"\n',
    '#include "util/perf/cpu_trace.h"\n#include "util/timespec.h"\n')
# The common WSI keeps AHardwareBuffer images for the wrapper (Termux only
# upstream); the X11 presentation itself stays on the plain Linux paths.
for f in ("src/vulkan/wsi/wsi_common.c", "src/vulkan/wsi/wsi_common.h",
          "src/vulkan/wsi/wsi_common_private.h"):
    q = root / f
    t = q.read_text()
    if "#ifdef __TERMUX__" not in t:
        sys.exit(f"{f}: no __TERMUX__ guard")
    q.write_text(t.replace("#ifdef __TERMUX__", "#if defined(__TERMUX__) || defined(WSI_HAVE_AHB)"))
sub("src/vulkan/meson.build", "if with_platform_windows\n",
    "if with_wrapper_vk\n  vulkan_wsi_list += '-DWSI_HAVE_AHB'\nendif\nif with_platform_windows\n")
sub("include/vulkan/vk_android_native_buffer.h",
    "#if defined(__ANDROID__) || defined(ANDROID) || defined __TERMUX__\n",
    "#if defined(__ANDROID__) || defined(ANDROID) || defined __TERMUX__ || defined(WSI_HAVE_AHB)\n")
# wrapper_log.c got these through adrenotools/driver.h.
sub(w + "wrapper_log.c", '#include "wrapper_log.h"\n',
    "#include <fcntl.h>\n#include <limits.h>\n#include <stdarg.h>\n#include <stdio.h>\n"
    "#include <stdlib.h>\n#include <unistd.h>\n\n#include \"wrapper_log.h\"\n")
# libc++ pulled these in transitively; libstdc++ does not.
sub(w + "spirv_patcher.hpp", "#define __SPIRV_PATCHER_HPP\n",
    "#define __SPIRV_PATCHER_HPP\n\n#include <stddef.h>\n#include <stdint.h>\n")
sub(w + "spirv_patcher.cpp", "#include <unordered_set>\n", "#include <unordered_set>\n#include <unordered_map>\n")
# Lomiri runs Xwayland with -shm (no glamor, so no DRI3). The CPU path can
# still hand frames over as MIT-SHM pixmaps through Present, which needs no
# DRI3; upstream only enables it when DRI3 is there, and falls back to
# xcb_put_image of every frame through the socket otherwise.
sub("src/vulkan/wsi/wsi_common_x11.c",
    "   if (wsi_conn->has_dri3 && wsi_conn->has_present && wants_shm) {\n",
    "   if (wsi_conn->has_present && wants_shm) {\n")
# Wayland, CPU path (wsi->sw: Lomiri's Mir offers these buffers no
# linux-dmabuf). With VK_EXT_external_memory_host the common WSI imports each
# wl_shm buffer's pages into the driver (GPU_SHM) and fails the whole
# swapchain when the driver refuses that import; then present by copying the
# frame into the wl_shm buffer instead (SHM_MEMCPY), which needs nothing
# beyond core Vulkan. WRAPPER_WL_SHM_COPY=1 skips the import attempt. The
# fallback is logged (WRAPPER_LOG_LEVEL=error).
wl = "src/vulkan/wsi/wsi_common_wayland.c"
sub(wl, '#include <loader/loader_wayland_helper.h>\n',
    '#include <loader/loader_wayland_helper.h>\n#include "util/u_debug.h"\n'
    '#include "../wrapper/wrapper_log.h"\n')
sub(wl, """static VkResult
wsi_wl_surface_create_swapchain(VkIcdSurfaceBase *icd_surface,
                                VkDevice device,
                                struct wsi_device *wsi_device,
                                const VkSwapchainCreateInfoKHR* pCreateInfo,
                                const VkAllocationCallbacks* pAllocator,
                                struct wsi_swapchain **swapchain_out)
{
""", """static VkResult
wsi_wl_surface_create_swapchain_mode(VkIcdSurfaceBase *icd_surface,
                                     VkDevice device,
                                     struct wsi_device *wsi_device,
                                     const VkSwapchainCreateInfoKHR* pCreateInfo,
                                     const VkAllocationCallbacks* pAllocator,
                                     struct wsi_swapchain **swapchain_out,
                                     bool shm_copy)
{
""")
sub(wl, """      if (wsi_device->has_import_memory_host &&
          !(WSI_DEBUG & WSI_DEBUG_NOSHM)) {""",
    """      if (wsi_device->has_import_memory_host && !shm_copy &&
          !(WSI_DEBUG & WSI_DEBUG_NOSHM)) {""")
sub(wl, """VkResult
wsi_wl_init_wsi(struct wsi_device *wsi_device,""", """static VkResult
wsi_wl_surface_create_swapchain(VkIcdSurfaceBase *icd_surface,
                                VkDevice device,
                                struct wsi_device *wsi_device,
                                const VkSwapchainCreateInfoKHR* pCreateInfo,
                                const VkAllocationCallbacks* pAllocator,
                                struct wsi_swapchain **swapchain_out)
{
   /* Once the driver has refused, later swapchains (every resize makes one)
    * go straight to copying. */
   static bool import_refused;
   bool import = wsi_device->sw && wsi_device->has_import_memory_host &&
                 !import_refused && !(WSI_DEBUG & WSI_DEBUG_NOSHM) &&
                 !debug_get_bool_option("WRAPPER_WL_SHM_COPY", false);
   VkResult result =
      wsi_wl_surface_create_swapchain_mode(icd_surface, device, wsi_device,
                                           pCreateInfo, pAllocator,
                                           swapchain_out, !import);
   if (result == VK_SUCCESS || !import)
      return result;

   WRAPPER_LOG(error, "Wayland swapchain with imported wl_shm pages failed "
               "(res %d); copying frames into wl_shm instead", result);
   result = wsi_wl_surface_create_swapchain_mode(icd_surface, device, wsi_device,
                                                 pCreateInfo, pAllocator,
                                                 swapchain_out, true);
   if (result == VK_SUCCESS)
      import_refused = true;
   return result;
}

VkResult
wsi_wl_init_wsi(struct wsi_device *wsi_device,""")
# X11, CPU path: MIT-SHM pixmaps need each SysV shm segment imported into the
# driver (VK_EXT_external_memory_host). When the driver refuses, present by
# xcb_put_image of the mapped frame instead, as without MIT-SHM, rather than
# failing the swapchain (and with it Zink on Xwayland). WRAPPER_X11_NO_SHM=1
# skips the import attempt.
x = "src/vulkan/wsi/wsi_common_x11.c"
sub(x, """static VkResult
x11_surface_create_swapchain(VkIcdSurfaceBase *icd_surface,
                             VkDevice device,
                             struct wsi_device *wsi_device,
                             const VkSwapchainCreateInfoKHR *pCreateInfo,
                             const VkAllocationCallbacks* pAllocator,
                             struct wsi_swapchain **swapchain_out)
{
""", """static VkResult
x11_surface_create_swapchain_mode(VkIcdSurfaceBase *icd_surface,
                                  VkDevice device,
                                  struct wsi_device *wsi_device,
                                  const VkSwapchainCreateInfoKHR *pCreateInfo,
                                  const VkAllocationCallbacks* pAllocator,
                                  struct wsi_swapchain **swapchain_out,
                                  bool no_shm)
{
""")
sub(x, "         .alloc_shm = wsi_conn->has_mit_shm ? &alloc_shm : NULL,\n",
    "         .alloc_shm = wsi_conn->has_mit_shm && !no_shm ? &alloc_shm : NULL,\n")
sub(x, "   chain->has_mit_shm = wsi_conn->has_mit_shm;\n",
    "   chain->has_mit_shm = wsi_conn->has_mit_shm && !no_shm;\n")
p2 = root / x
t = p2.read_text()
anchor = "\nstatic void\nwsi_x11_finish_wsi("
if t.count(anchor) != 1:
    anchor = "\nVkResult\nwsi_x11_init_wsi("
if t.count(anchor) != 1:
    sys.exit(f"{x}: no anchor for the X11 swapchain wrapper")
t = t.replace(anchor, """
static VkResult
x11_surface_create_swapchain(VkIcdSurfaceBase *icd_surface,
                             VkDevice device,
                             struct wsi_device *wsi_device,
                             const VkSwapchainCreateInfoKHR *pCreateInfo,
                             const VkAllocationCallbacks* pAllocator,
                             struct wsi_swapchain **swapchain_out)
{
   static bool import_refused;
   bool shm = wsi_device->sw && wsi_device->has_import_memory_host &&
              !import_refused && !(WSI_DEBUG & WSI_DEBUG_NOSHM) &&
              !debug_get_bool_option("WRAPPER_X11_NO_SHM", false);
   VkResult result =
      x11_surface_create_swapchain_mode(icd_surface, device, wsi_device,
                                        pCreateInfo, pAllocator,
                                        swapchain_out, !shm);
   if (result == VK_SUCCESS || !shm)
      return result;

   WRAPPER_LOG(error, "X11 swapchain with imported MIT-SHM segments failed "
               "(res %d); putting frames through the socket instead", result);
   result = x11_surface_create_swapchain_mode(icd_surface, device, wsi_device,
                                              pCreateInfo, pAllocator,
                                              swapchain_out, true);
   if (result == VK_SUCCESS)
      import_refused = true;
   return result;
}
""" + anchor, 1)
if '#include "../wrapper/wrapper_log.h"' not in t:
    t = t.replace('#include "util/u_debug.h"\n', '#include "util/u_debug.h"\n#include "../wrapper/wrapper_log.h"\n', 1)
if '#include "../wrapper/wrapper_log.h"' not in t:
    sys.exit(f"{x}: no place for the wrapper_log.h include")
p2.write_text(t)
print("ported")
