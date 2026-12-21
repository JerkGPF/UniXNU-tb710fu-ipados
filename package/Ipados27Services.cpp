// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB710FU iPadOS 27 (24A446) M1 OS services bootstrap:
// Starts SM8650 CPU EPSS/L3 frequency scaling and exposes the COM5 `ioreg` helper.
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void tb710fu_cpufreq_start(void) __attribute__((weak_import));
extern "C" int tb710fu_input_start(void) __attribute__((weak_import));
extern "C" void tb710fu_sensors_start(void) __attribute__((weak_import));
extern "C" void tb710fu_a750_prepare_firmware(void) __attribute__((weak_import));
extern "C" void tb710fu_adsp_probe(void) __attribute__((weak_import));
extern "C" void tb710fu_battery_start(void) __attribute__((weak_import));
extern "C" void tb710fu_battery_meta_init(void) __asm__("__GLOBAL__sub_I_Tb710fuBattery.cpp") __attribute__((weak_import));
extern "C" void tb710fu_otg_meta_init(void) __asm__("__GLOBAL__sub_I_Tb710fuOtg.cpp") __attribute__((weak_import));
extern "C" void tb710fu_otg_start(void) __attribute__((weak_import));
extern "C" void tb710fu_audio_meta_init(void) __asm__("__GLOBAL__sub_I_Tb710fuAudioService.cpp") __attribute__((weak_import));
extern "C" void tb710fu_audio_start(void) __attribute__((weak_import));
extern "C" int tb710fu_iris_validate_boot_firmware(void) __attribute__((weak_import));
extern "C" void tb710fu_iris_preload_addon_firmware(void) __attribute__((weak_import));
extern "C" void tb710fu_iris33_start(void) __attribute__((weak_import));
extern "C" void tb710fu_wifi_probe(void) __attribute__((weak_import));
extern "C" void tb710fu_bluetooth_probe(void) __attribute__((weak_import));
extern "C" void native_legacy_shell_report(void) __attribute__((weak_import));

/* iPadOS 27 (24A446) swap request layout from scripts/legacy-display-24A446.json. */
extern "C" const unsigned native_legacy_request_layout[6] = {
    17u, 81u, 984u, 996u, 1008u, 2944u,
};

#if !defined(XNU_TB710FU_A750) || !XNU_TB710FU_A750
/* M1 fallback stubs when built without libTb710fuA750.a. */
extern "C" {

bool native_adreno_fences(uint32_t *submitted, uint32_t *retired)
{
    if (submitted) {
        *submitted = 0;
    }
    if (retired) {
        *retired = 0;
    }
    return false;
}

bool native_adreno_fences_detail(uint32_t *a, uint32_t *b, uint32_t *c)
{
    if (a) {
        *a = 0;
    }
    if (b) {
        *b = 0;
    }
    if (c) {
        *c = 0;
    }
    return false;
}

int native_gpu_trace_enabled(void)
{
    return 0;
}

void native_gpu_trace_record(uint32_t event, uint32_t pid,
                             const uint64_t *values, uint32_t count)
{
    (void)event;
    (void)pid;
    (void)values;
    (void)count;
}

/* The input probe's NGPUADD2 firmware reader is linked from Tb710fuInput on
 * iPadOS; keep stubs only for configurations that omit the input archive. */
#if !defined(XNU_TB710FU_INPUT) || !XNU_TB710FU_INPUT
int tb710fu_fw_open_addon_path(const char *path, void **handle, uint64_t *size)
{
    (void)path;
    if (handle) {
        *handle = nullptr;
    }
    if (size) {
        *size = 0;
    }
    return -1;
}

int tb710fu_fw_read(void *handle, uint64_t offset, void *to, size_t length)
{
    (void)handle;
    (void)offset;
    (void)to;
    (void)length;
    return -1;
}

void tb710fu_fw_close(void *handle)
{
    (void)handle;
}
#endif /* !XNU_TB710FU_INPUT */

}  // extern "C"
#endif /* !XNU_TB710FU_A750 */

/* Strong M1 fallbacks for optional arm64e symbols omitted in iPadOS 27 M1 so the
 * kernel emits zero chained-fixup weak-lookup imports during prelink. */
extern "C" {

bool ml_static_mfree_prepare(vm_offset_t vaddr, vm_size_t size)
{
    (void)vaddr;
    (void)size;
    return false;
}

/* Optional macOS-only IOMemoryDescriptor pager-close hook (tb710fu xnu
 * gpupool-device-pager-close); absent on iPadOS 27, so report unsupported. */
int iokit_physical_descriptor_close_notify(void *md, void (*handler)(void *), void *ctx)
{
    (void)md;
    (void)handler;
    (void)ctx;
    return 46; /* KERN_NOT_SUPPORTED */
}

/* Optional macOS CDC display/driver/shell hooks referenced by CdcXnu.c.
 * On iPadOS 27, display bring-up runs via native_legacy_display_probe(). */
void native_tb710fu_gop_display_start(void) {}
#if !defined(XNU_TB710FU_A750) || !XNU_TB710FU_A750
void tb710fu_a750_start(void) {}

void tb710fu_a750_report(void)
{
    printf("TB710FU SHELL: gpu not linked in iPadOS 27 M1\n");
}
#endif /* !XNU_TB710FU_A750 */

#if !defined(XNU_TB710FU_INPUT) || !XNU_TB710FU_INPUT
bool tb710fu_backlight_power(bool on)
{
    (void)on;
    printf("TB710FU SHELL: bl not linked in iPadOS 27 M1\n");
    return false;
}

void tb710fu_backlight_report(void)
{
    printf("TB710FU SHELL: bl not linked in iPadOS 27 M1\n");
}

int tb710fu_backlight_set_level(uint32_t level)
{
    (void)level;
    return -1;
}
#endif /* !XNU_TB710FU_INPUT */

void tb710fu_gop_display_report(void)
{
    if (native_legacy_shell_report) {
        native_legacy_shell_report();
        return;
    }
    printf("TB710FU SHELL: disp uses NativeLegacyDisplay in iPadOS 27 M1\n");
}

void tb710fu_gop_frame_command(const char *arg,
                               void (*emit)(const char *, size_t))
{
    (void)arg;
    (void)emit;
    printf("TB710FU FRAME error reason=unavailable\n");
}

#if !defined(XNU_TB710FU_INPUT) || !XNU_TB710FU_INPUT
void tb710fu_input_report(void)
{
    printf("TB710FU SHELL: input not linked in iPadOS 27 M1\n");
}

void tb710fu_input_type(const char *text)
{
    (void)text;
    printf("TB710FU SHELL: type not linked in iPadOS 27 M1\n");
}
#endif /* !XNU_TB710FU_INPUT */

}  // extern "C"

namespace {
uint32_t gIpadosServicesStarted = 0;
}

extern "C" void native_tb710fu_ipados_services_start(void)
{
    if (__atomic_exchange_n(&gIpadosServicesStarted, 1u, __ATOMIC_ACQ_REL)) {
        return;
    }
    if (tb710fu_cpufreq_start) {
        tb710fu_cpufreq_start();
    }
    if (tb710fu_a750_prepare_firmware) {
        tb710fu_a750_prepare_firmware();
    }
    void *metaHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!metaHandle) {
        printf("TB710FU iPadOS Services: preModLoad failed\n");
        return;
    }
    if (tb710fu_battery_meta_init) {
        tb710fu_battery_meta_init();
    }
    if (tb710fu_otg_meta_init) {
        tb710fu_otg_meta_init();
    }
    if (tb710fu_audio_meta_init) {
        tb710fu_audio_meta_init();
    }
    const OSReturn metaStatus = OSMetaClass::postModLoad(metaHandle);
    if (metaStatus != kOSReturnSuccess) {
        printf("TB710FU iPadOS Services: postModLoad failed %x\n", metaStatus);
        return;
    }
    if (tb710fu_wifi_probe) {
        tb710fu_wifi_probe();
    }
    if (tb710fu_bluetooth_probe) {
        tb710fu_bluetooth_probe();
    }
    if (tb710fu_adsp_probe) {
        tb710fu_adsp_probe();
    }
    if (tb710fu_audio_start) {
        tb710fu_audio_start();
    }
    if (tb710fu_iris_validate_boot_firmware) {
        (void)tb710fu_iris_validate_boot_firmware();
    }
    if (tb710fu_iris_preload_addon_firmware) {
        tb710fu_iris_preload_addon_firmware();
    }
    if (tb710fu_iris33_start) {
        tb710fu_iris33_start();
    }
    if (tb710fu_battery_start) {
        tb710fu_battery_start();
    }
    if (tb710fu_input_start) {
        tb710fu_input_start();
    }
    if (tb710fu_sensors_start) {
        tb710fu_sensors_start();
    }
    if (tb710fu_otg_start) {
        tb710fu_otg_start();
    }
    printf("TB710FU iPadOS Services: started (cpufreq=%d adsp=%d battery=%d input=%d sensors=%d otg=%d audio=%d wifi=%d bt=%d a750=%d iris=%d)\n",
           tb710fu_cpufreq_start ? 1 : 0, tb710fu_adsp_probe ? 1 : 0,
           tb710fu_battery_start ? 1 : 0, tb710fu_input_start ? 1 : 0,
           tb710fu_sensors_start ? 1 : 0, tb710fu_otg_start ? 1 : 0,
           tb710fu_audio_start ? 1 : 0, tb710fu_wifi_probe ? 1 : 0,
           tb710fu_bluetooth_probe ? 1 : 0, tb710fu_a750_prepare_firmware ? 1 : 0,
           tb710fu_iris33_start ? 1 : 0);
}

/* ---------------------------------------------------------------------------
 * COM5 debug shell: ioreg <text>.
 * ------------------------------------------------------------------------- */
namespace {

bool ioreg_contains(const char *text, const char *needle)
{
    if (!text || !needle || !needle[0]) {
        return false;
    }
    for (const char *start = text; *start; ++start) {
        const char *t = start;
        const char *n = needle;
        while (*t && *n && *t == *n) {
            ++t;
            ++n;
        }
        if (!*n) {
            return true;
        }
    }
    return false;
}

}

extern "C" void tb710fu_ioreg_dump(const char *filter)
{
    const unsigned limit = 64u;
    unsigned visited = 0u, shown = 0u, skipped = 0u;
    auto iterator = IORegistryIterator::iterateOver(gIOServicePlane,
                                                   kIORegistryIterateRecursively);
    if (!iterator) {
        printf("TB710FU IOREG: iterator unavailable\n");
        return;
    }
    printf("TB710FU IOREG: begin plane=IOService filter=%s\n",
           filter && filter[0] ? filter : "*");
    while (IORegistryEntry *entry = iterator->getNextObject()) {
        ++visited;
        const char *name = entry->getName();
        const OSMetaClass *meta = entry->getMetaClass();
        const char *className = meta ? meta->getClassName() : "?";
        if (filter && filter[0] && !ioreg_contains(name, filter) &&
            !ioreg_contains(className, filter)) {
            continue;
        }
        if (shown >= limit) {
            ++skipped;
            continue;
        }
        IOService *service = OSDynamicCast(IOService, entry);
        const IOOptionBits state = service ? service->getState() : 0u;
        printf("TB710FU IOREG: %s class=%s busy=%u registered=%u state=%x\n",
               name ? name : "?", className,
               service ? (unsigned)service->getBusyState() : 0u,
               (unsigned)((state & kIOServiceRegisteredState) != 0), (unsigned)state);
        ++shown;
    }
    printf("TB710FU IOREG: end visited=%u shown=%u skipped=%u\n", visited, shown, skipped);
#if !defined(IOKIT_ENABLE_SHARED_PTR)
    iterator->release();
#endif
}
