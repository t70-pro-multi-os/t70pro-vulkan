/* Offline harness only: stands in for Android's /system/lib64/libvulkan.so
 * under the T70 wrapper ICD. It forwards to Mesa's lavapipe ICD and reports
 * the device as an integrated GPU, as the Mali-G57 driver does, so that Mesa
 * picks Zink on it the way it would on the tablet (Zink never infers itself
 * onto a CPU device).
 *
 * SPDX-License-Identifier: MIT
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

typedef PFN_vkVoidFunction (VKAPI_PTR *icd_gipa_t)(VkInstance, const char *);
static icd_gipa_t icd_gipa;
static PFN_vkGetPhysicalDeviceProperties real_props;
static PFN_vkGetPhysicalDeviceProperties2 real_props2;

static void load(void)
{
   if (icd_gipa)
      return;
   const char *lib = getenv("FAKE_ANDROID_ICD");
   void *h = dlopen(lib ? lib : "libvulkan_lvp.so", RTLD_NOW | RTLD_LOCAL);
   if (!h) {
      fprintf(stderr, "fake-android-vulkan: %s\n", dlerror());
      exit(1);
   }
   icd_gipa = (icd_gipa_t)dlsym(h, "vk_icdGetInstanceProcAddr");
}

static VKAPI_ATTR void VKAPI_CALL
props(VkPhysicalDevice pd, VkPhysicalDeviceProperties *p)
{
   real_props(pd, p);
   p->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
}

static VKAPI_ATTR void VKAPI_CALL
props2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2 *p)
{
   real_props2(pd, p);
   p->properties.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
}


/* lavapipe has no VK_KHR_external_semaphore_fd / external_fence_fd, which
 * the Mali driver has and the wrapper's WSI relies on: on acquire it imports
 * an already-signalled sync file (fd -1) into the app's semaphore or fence.
 * Offer the two extensions and do that one import with an empty submit. */
static const char *fake_exts[] = { "VK_KHR_external_semaphore_fd", "VK_KHR_external_fence_fd" };
static PFN_vkEnumerateDeviceExtensionProperties real_enum_dev_exts;
static PFN_vkCreateDevice real_create_device;
static PFN_vkGetDeviceProcAddr real_gdpa;
static PFN_vkGetDeviceQueue real_get_queue;
static PFN_vkQueueSubmit real_submit;
static VkQueue last_queue;

static VKAPI_ATTR VkResult VKAPI_CALL
enum_dev_exts(VkPhysicalDevice pd, const char *layer, uint32_t *n, VkExtensionProperties *p)
{
   uint32_t real_n = 0;
   VkResult r = real_enum_dev_exts(pd, layer, &real_n, NULL);
   if (r != VK_SUCCESS || layer)
      return real_enum_dev_exts(pd, layer, n, p);
   if (!p) {
      *n = real_n + 2;
      return VK_SUCCESS;
   }
   VkExtensionProperties *all = calloc(real_n + 2, sizeof(*all));
   real_enum_dev_exts(pd, NULL, &real_n, all);
   for (int i = 0; i < 2; i++) {
      strcpy(all[real_n + i].extensionName, fake_exts[i]);
      all[real_n + i].specVersion = 1;
   }
   uint32_t total = real_n + 2, out = *n < total ? *n : total;
   memcpy(p, all, out * sizeof(*p));
   free(all);
   *n = out;
   return out < total ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_device(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
              const VkAllocationCallbacks *a, VkDevice *out)
{
   VkDeviceCreateInfo c = *ci;
   const char **names = calloc(ci->enabledExtensionCount + 1, sizeof(char *));
   c.enabledExtensionCount = 0;
   for (uint32_t i = 0; i < ci->enabledExtensionCount; i++)
      if (strcmp(ci->ppEnabledExtensionNames[i], fake_exts[0]) &&
          strcmp(ci->ppEnabledExtensionNames[i], fake_exts[1]))
         names[c.enabledExtensionCount++] = ci->ppEnabledExtensionNames[i];
   c.ppEnabledExtensionNames = names;
   VkResult r = real_create_device(pd, &c, a, out);
   free(names);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
get_queue(VkDevice d, uint32_t f, uint32_t i, VkQueue *q)
{
   real_get_queue(d, f, i, q);
   last_queue = *q;
}

static VKAPI_ATTR VkResult VKAPI_CALL
import_sem_fd(VkDevice d, const VkImportSemaphoreFdInfoKHR *info)
{
   if (info->fd != -1 || !last_queue)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   return real_submit(last_queue, 1, &(VkSubmitInfo){
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .signalSemaphoreCount = 1, .pSignalSemaphores = &info->semaphore }, VK_NULL_HANDLE);
}

static VKAPI_ATTR VkResult VKAPI_CALL
import_fence_fd(VkDevice d, const VkImportFenceFdInfoKHR *info)
{
   if (info->fd != -1 || !last_queue)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   return real_submit(last_queue, 0, NULL, info->fence);
}


/* Count Mesa-private WSI structures (sTypes 1000001002-1000001006) that reach
 * this stand-in for the Android driver; the real one does not know them. */
static unsigned mesa_structs_seen;
static unsigned host_imports_refused;
static PFN_vkCreateImage real_create_image;
static PFN_vkAllocateMemory real_alloc_mem;
static PFN_vkQueueSubmit real_submit_hooked;

static void
count_mesa(const void *chain)
{
   for (const VkBaseInStructure *b = chain; b; b = b->pNext)
      if ((int)b->sType >= 1000001002 && (int)b->sType <= 1000001006)
         mesa_structs_seen++;
}

static void
report(void)
{
   fprintf(stderr, "fake-android-vulkan: Mesa-private structures received: %u\n", mesa_structs_seen);
   if (getenv("FAKE_ANDROID_REFUSE_HOST_IMPORT"))
      fprintf(stderr, "fake-android-vulkan: host pointer imports refused: %u\n", host_imports_refused);
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_image(VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *out)
{
   count_mesa(ci->pNext);
   return real_create_image(d, ci, a, out);
}

/* FAKE_ANDROID_REFUSE_HOST_IMPORT=1: refuse VkImportMemoryHostPointerInfoEXT
 * (VK_EXT_external_memory_host still offered) with the result GTK 4's Vulkan
 * renderer reported for its swapchain on the tablet,
 * VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT, to test the WSI's
 * fallback to copying frames into wl_shm. */

static VKAPI_ATTR VkResult VKAPI_CALL
alloc_mem(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out)
{
   count_mesa(ai->pNext);
   if (getenv("FAKE_ANDROID_REFUSE_HOST_IMPORT")) {
      for (const VkBaseInStructure *b = ai->pNext; b; b = b->pNext)
         if (b->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) {
            host_imports_refused++;
            return VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT;
         }
   }
   return real_alloc_mem(d, ai, a, out);
}

static VKAPI_ATTR VkResult VKAPI_CALL
submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
   for (uint32_t i = 0; i < n; i++)
      count_mesa(si[i].pNext);
   return real_submit_hooked(q, n, si, f);
}

static PFN_vkVoidFunction
counting_hook(const char *name, PFN_vkVoidFunction f)
{
   static int once;
   if (!once && getenv("FAKE_ANDROID_REPORT")) {
      once = 1;
      atexit(report);
   }
   if (!f)
      return NULL;
   if (!strcmp(name, "vkCreateImage")) {
      real_create_image = (PFN_vkCreateImage)f;
      return (PFN_vkVoidFunction)create_image;
   }
   if (!strcmp(name, "vkAllocateMemory")) {
      real_alloc_mem = (PFN_vkAllocateMemory)f;
      return (PFN_vkVoidFunction)alloc_mem;
   }
   if (!strcmp(name, "vkQueueSubmit")) {
      real_submit_hooked = (PFN_vkQueueSubmit)f;
      return (PFN_vkVoidFunction)submit;
   }
   return NULL;
}

static PFN_vkVoidFunction
device_hook(const char *name)
{
   if (!strcmp(name, "vkImportSemaphoreFdKHR"))
      return (PFN_vkVoidFunction)import_sem_fd;
   if (!strcmp(name, "vkImportFenceFdKHR"))
      return (PFN_vkVoidFunction)import_fence_fd;
   return NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
gdpa(VkDevice d, const char *name)
{
   PFN_vkVoidFunction h = device_hook(name);
   if (h)
      return h;
   PFN_vkVoidFunction f = real_gdpa(d, name);
   PFN_vkVoidFunction c = counting_hook(name, f);
   if (c)
      return c;
   if (f && !strcmp(name, "vkGetDeviceQueue")) {
      real_get_queue = (PFN_vkGetDeviceQueue)f;
      return (PFN_vkVoidFunction)get_queue;
   }
   if (f && !strcmp(name, "vkGetDeviceProcAddr"))
      return (PFN_vkVoidFunction)gdpa;
   return f;
}

/* Static, so the pointer handed out is this one and not the Khronos
 * loader's vkGetInstanceProcAddr, which a global lookup would bind to. */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
gipa(VkInstance instance, const char *name)
{
   load();
   /* Keep later lookups (the wrapper re-fetches vkGetInstanceProcAddr through
    * the instance) coming back here. */
   if (!strcmp(name, "vkGetInstanceProcAddr"))
      return (PFN_vkVoidFunction)gipa;
   PFN_vkVoidFunction f = icd_gipa(instance, name);
   if (!f || !instance)
      return f;
   if (!real_submit)
      real_submit = (PFN_vkQueueSubmit)icd_gipa(instance, "vkQueueSubmit");
   PFN_vkVoidFunction h = device_hook(name);
   if (h)
      return h;
   PFN_vkVoidFunction c = counting_hook(name, f);
   if (c)
      return c;
   if (!strcmp(name, "vkEnumerateDeviceExtensionProperties")) {
      real_enum_dev_exts = (PFN_vkEnumerateDeviceExtensionProperties)f;
      return (PFN_vkVoidFunction)enum_dev_exts;
   }
   if (!strcmp(name, "vkCreateDevice")) {
      real_create_device = (PFN_vkCreateDevice)f;
      return (PFN_vkVoidFunction)create_device;
   }
   if (!strcmp(name, "vkGetDeviceProcAddr")) {
      real_gdpa = (PFN_vkGetDeviceProcAddr)f;
      return (PFN_vkVoidFunction)gdpa;
   }
   if (!strcmp(name, "vkGetDeviceQueue")) {
      real_get_queue = (PFN_vkGetDeviceQueue)f;
      return (PFN_vkVoidFunction)get_queue;
   }
   if (!strcmp(name, "vkGetPhysicalDeviceProperties")) {
      real_props = (PFN_vkGetPhysicalDeviceProperties)f;
      return (PFN_vkVoidFunction)props;
   }
   if (!strcmp(name, "vkGetPhysicalDeviceProperties2") ||
       !strcmp(name, "vkGetPhysicalDeviceProperties2KHR")) {
      real_props2 = (PFN_vkGetPhysicalDeviceProperties2)f;
      return (PFN_vkVoidFunction)props2;
   }
   return f;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
   return gipa(instance, name);
}

VKAPI_ATTR VkResult VKAPI_CALL
vkCreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out)
{
   load();
   return ((PFN_vkCreateInstance)icd_gipa(NULL, "vkCreateInstance"))(ci, a, out);
}

VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceVersion(uint32_t *v)
{
   load();
   return ((PFN_vkEnumerateInstanceVersion)icd_gipa(NULL, "vkEnumerateInstanceVersion"))(v);
}

VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *n, VkExtensionProperties *p)
{
   load();
   return ((PFN_vkEnumerateInstanceExtensionProperties)
           icd_gipa(NULL, "vkEnumerateInstanceExtensionProperties"))(layer, n, p);
}

VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(uint32_t *n, VkLayerProperties *p)
{
   (void)p;
   *n = 0;
   return VK_SUCCESS;
}
