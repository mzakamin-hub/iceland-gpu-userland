/*
 * iceland-agx-gl-probe: standalone arm64e verification tool for Track B5
 * (AGXAccelerator IOGPUSurfaceMTL type=0x20 + GL Surface Broker type=0).
 * Uses public IOKit + CoreFoundation frameworks only (zero Xcode/Python deps).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct accel_rect {
    int16_t x, y, w, h;
};

struct accel_region {
    uint32_t num_rects;
    struct accel_rect bounds;
    struct accel_rect rect0;
};

struct accel_surf_info {
    uint64_t address[4];
    uint32_t rowbytes;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t flags;
    uint32_t color_temp[4];
    uint32_t type_dep[4];
}; /* 0x58 = 88 bytes, matches IcelandGlSurface.h AccelSurfaceInfo */

int main(void) {
    int fails = 0;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AGXAccelerator"));
    printf("AGXAccelerator service=0x%x\n", (unsigned)svc);
    if (!svc) {
        fprintf(stderr, "FAIL: AGXAccelerator service not found\n");
        return 1;
    }

    /* 1. Test type=0x20 (IOGPUSurfaceMTL) */
    io_connect_t c20 = MACH_PORT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0x20, &c20);
    printf("open(0x20) rc=0x%x conn=0x%x\n", (unsigned)kr, (unsigned)c20);
    if (kr != KERN_SUCCESS || c20 == MACH_PORT_NULL) {
        fails++;
    } else {
        uint64_t out[4] = {0};
        uint32_t ocnt = 1;
        kr = IOConnectCallScalarMethod(c20, 2, NULL, 0, out, &ocnt);
        printf("surf GetState(2) rc=0x%x state=0x%llx\n", (unsigned)kr, (unsigned long long)out[0]);
        if (kr != KERN_SUCCESS) fails++;

        uint64_t in2[2] = {0x10, 0}; /* kCtrlSupportsIOSurface */
        ocnt = 1; out[0] = 0;
        kr = IOConnectCallScalarMethod(c20, 16, in2, 2, out, &ocnt);
        printf("surf Control(SupportsIOSurface=0x10) rc=0x%x val=%llu\n", (unsigned)kr, (unsigned long long)out[0]);
        if (kr != KERN_SUCCESS || out[0] != 1) fails++;

        in2[0] = 0x11; in2[1] = 0; /* kCtrlGetBufferCount */
        ocnt = 1; out[0] = 0;
        kr = IOConnectCallScalarMethod(c20, 16, in2, 2, out, &ocnt);
        printf("surf Control(GetBufferCount=0x11) rc=0x%x val=%llu\n", (unsigned)kr, (unsigned long long)out[0]);
        if (kr != KERN_SUCCESS || out[0] != 2) fails++;

        /* kSelSurfSetIDMode (7): sid=0x7778, mode=0x80000004 (BGRA32 windowed) */
        uint64_t id_in[2] = {0x7778ULL, 0x0024ULL};
        kr = IOConnectCallScalarMethod(c20, 7, id_in, 2, NULL, NULL);
        printf("surf SetIDMode(7) rc=0x%x\n", (unsigned)kr);
        if (kr != KERN_SUCCESS) fails++;

        /* kSelSurfSetShape (9): 64x64 region */
        struct accel_region rgn;
        memset(&rgn, 0, sizeof(rgn));
        rgn.num_rects = 1;
        rgn.bounds.w = 64; rgn.bounds.h = 64;
        rgn.rect0.w = 64; rgn.rect0.h = 64;
        uint64_t sh_in[2] = {0, 0};
        kr = IOConnectCallMethod(c20, 9, sh_in, 2, &rgn, sizeof(rgn), NULL, NULL, NULL, NULL);
        printf("surf SetShape(9) rc=0x%x\n", (unsigned)kr);
        if (kr != KERN_SUCCESS) fails++;

        /* kSelSurfControl cmd=0x14 (CopyBufferPort, GL idx 0 -> slot 1 BACK) */
        in2[0] = 0x14; in2[1] = 0;
        ocnt = 1; out[0] = 0;
        kr = IOConnectCallScalarMethod(c20, 16, in2, 2, out, &ocnt);
        printf("surf Control(CopyBufferPort=0x14) rc=0x%x port=0x%llx\n", (unsigned)kr, (unsigned long long)out[0]);
        if (kr != KERN_SUCCESS || out[0] == 0) {
            fails++;
        } else {
            mach_port_deallocate(mach_task_self(), (mach_port_t)out[0]);
        }

        /* kSelSurfReadLock (12) */
        struct accel_surf_info info;
        memset(&info, 0, sizeof(info));
        size_t info_sz = sizeof(info);
        kr = IOConnectCallStructMethod(c20, 12, NULL, 0, &info, &info_sz);
        printf("surf ReadLock(12) rc=0x%x out_sz=%zu\n", (unsigned)kr, info_sz);
        if (kr != KERN_SUCCESS) fails++;

        IOServiceClose(c20);
    }

    /* 2. Test type=0x0 (GL Surface Broker) */
    io_connect_t c0 = MACH_PORT_NULL;
    kr = IOServiceOpen(svc, mach_task_self(), 0x0, &c0);
    printf("open(0x0) rc=0x%x conn=0x%x\n", (unsigned)kr, (unsigned)c0);
    if (kr != KERN_SUCCESS || c0 == MACH_PORT_NULL) {
        fails++;
    } else {
        uint64_t a_in[7] = {0x7777ULL, 0, 0, 0, 64, 64, 0};
        uint64_t a_out[8] = {0};
        uint32_t acnt = 8;
        kr = IOConnectCallScalarMethod(c0, 23, a_in, 7, a_out, &acnt);
        printf("broker Attach(23) rc=0x%x eff=%llux%llu surf=%llux%llu gen=%llu ports=0x%llx,0x%llx\n",
               (unsigned)kr, (unsigned long long)a_out[0], (unsigned long long)a_out[1],
               (unsigned long long)a_out[2], (unsigned long long)a_out[3],
               (unsigned long long)a_out[5], (unsigned long long)a_out[6], (unsigned long long)a_out[7]);
        if (kr != KERN_SUCCESS || a_out[0] != 64 || a_out[1] != 64 || a_out[6] == 0 || a_out[7] == 0) {
            fails++;
        } else {
            mach_port_deallocate(mach_task_self(), (mach_port_t)a_out[6]);
            mach_port_deallocate(mach_task_self(), (mach_port_t)a_out[7]);

            uint64_t q_in[1] = {0x7777ULL};
            uint64_t q_out[4] = {0};
            uint32_t qcnt = 4;
            kr = IOConnectCallScalarMethod(c0, 20, q_in, 1, q_out, &qcnt);
            printf("broker Query(20) rc=0x%x found=%llu dim=%llux%llu\n",
                   (unsigned)kr, (unsigned long long)q_out[0],
                   (unsigned long long)q_out[1], (unsigned long long)q_out[2]);
            if (kr != KERN_SUCCESS || q_out[0] != 1 || q_out[1] != 64 || q_out[2] != 64) fails++;

            uint64_t p_in[4] = {0x7777ULL, a_out[5], 0, 3};
            kr = IOConnectCallScalarMethod(c0, 24, p_in, 4, NULL, NULL);
            printf("broker Present(24) rc=0x%x\n", (unsigned)kr);
            if (kr != KERN_SUCCESS) fails++;

            kr = IOConnectCallScalarMethod(c0, 22, q_in, 1, NULL, NULL);
            printf("broker Unreg(22) rc=0x%x\n", (unsigned)kr);
            if (kr != KERN_SUCCESS) fails++;
        }
        IOServiceClose(c0);
    }

    IOObjectRelease(svc);
    printf("AGX-GL-PROBE: %s (fails=%d)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
