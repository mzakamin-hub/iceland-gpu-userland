/* tu-create-timing.c (MESAGPUINT, 12 Dec 2026; MIT-style like the Mesa files it times).
 * Cold vkCreateDevice timer for the c1 Turnip builtin-pack A/B (refadd REPORT section 5 row 4 method:
 * 15x alternating cold spawns). One process = one cold load: dlopen the ICD dylib named in argv[1],
 * resolve vk_icdGetInstanceProcAddr, create instance + first physical device + device, print elapsed
 * wall time for instance+device creation, destroy and exit. No Vulkan headers needed beyond the
 * minimal declarations below (the CI tools build has only the macOS SDK).
 * Build (gpu-userland userland/tools component, integrator adds the tool line):
 *   xcrun --sdk macosx clang -target arm64e-apple-macos27.0 -isysroot $SDK_PATH -O2 -o tu-create-timing tu-create-timing.c -ldl
 * Output line: TU-TIME label=<argv2> create_ms=<float> instance_rc=<int> device_rc=<int>
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

typedef int32_t VkResult;
typedef void *VkInstance;
typedef void *VkPhysicalDevice;
typedef void *VkDevice;
typedef void *VkQueue;
typedef const void *(*PFN_vk_icdGetInstanceProcAddr)(const char *);

typedef VkResult (*PFN_vkCreateInstance)(const void *, const void *, VkInstance *);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t *, VkPhysicalDevice *);
typedef VkResult (*PFN_vkCreateDevice)(VkPhysicalDevice, const void *, const void *, VkDevice *);
typedef void (*PFN_vkDestroyDevice)(VkDevice, const void *);
typedef void (*PFN_vkDestroyInstance)(VkInstance, const void *);

static double now_ms(void)
{
   struct timeval tv;
   gettimeofday(&tv, NULL);
   return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

int main(int argc, char **argv)
{
   if (argc < 3) {
      fprintf(stderr, "usage: %s <libvulkan_freedreno.dylib> <label>\n", argv[0]);
      return 2;
   }
   void *icd = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!icd) {
      const char *err = dlerror();
      printf("TU-TIME label=%s create_ms=-1 instance_rc=-99 device_rc=-99 dlopen_failed=%s\n",
             argv[2], err ? err : "?");
      return 1;
   }
   PFN_vk_icdGetInstanceProcAddr get_proc =
      (PFN_vk_icdGetInstanceProcAddr)dlsym(icd, "vk_icdGetInstanceProcAddr");
   if (!get_proc) {
      printf("TU-TIME label=%s create_ms=-1 instance_rc=-98 device_rc=-98 no_icd_entry\n", argv[2]);
      return 1;
   }
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)get_proc("vkCreateInstance");
   PFN_vkEnumeratePhysicalDevices enum_devices =
      (PFN_vkEnumeratePhysicalDevices)get_proc("vkEnumeratePhysicalDevices");
   PFN_vkCreateDevice create_device = (PFN_vkCreateDevice)get_proc("vkCreateDevice");
   PFN_vkDestroyDevice destroy_device = (PFN_vkDestroyDevice)get_proc("vkDestroyDevice");
   PFN_vkDestroyInstance destroy_instance = (PFN_vkDestroyInstance)get_proc("vkDestroyInstance");

   /* Minimal zeroed create infos: sType values are the loader-less ICD ABI values
    * (VK_STRUCTURE_TYPE_CREATE_INSTANCE_INFO=1, DEVICE_CREATE_INFO=3,
    * APPLICATION_INFO=0). First words only; the ICD reads pNext/enabled counts. */
   double t0 = now_ms();
   uint64_t inst_info[4] = {1, 0, 0, 0};
   uint64_t app_info[3] = {0, 0, 0};
   inst_info[1] = (uint64_t)app_info;
   VkInstance instance = NULL;
   VkResult irc = create_instance(inst_info, NULL, &instance);
   VkResult drc = -1;
   if (irc == 0 && instance) {
      VkPhysicalDevice phys = NULL;
      uint32_t n = 0;
      if (enum_devices(instance, &n, NULL) == 0 && n > 0 &&
          enum_devices(instance, &n, &phys) == 0 && phys) {
         uint64_t dev_info[5] = {3, 0, 0, 0, 0};
         float prio = 1.0f;
         uint64_t qci[3] = {0, 1, (uint64_t)(uintptr_t)&prio}; /* queueFamilyIndex=0, count=1, pPriorities */
         dev_info[2] = 0; /* flags */
         dev_info[3] = 1; /* queueCreateInfoCount */
         dev_info[4] = (uint64_t)(uintptr_t)qci;
         VkDevice device = NULL;
         drc = create_device(phys, dev_info, NULL, &device);
         if (drc == 0 && device && destroy_device)
            destroy_device(device, NULL);
      }
   }
   double ms = now_ms() - t0;
   printf("TU-TIME label=%s create_ms=%.3f instance_rc=%d device_rc=%d\n",
          argv[2], ms, (int)irc, (int)drc);
   fflush(stdout);
   if (instance && destroy_instance)
      destroy_instance(instance, NULL);
   return (irc == 0 && drc == 0) ? 0 : 1;
}
