/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Boot-addon firmware reader for the TB710FU touch driver on iPadOS 27.
 *
 * The payload carries kernel.macho.gpuaddon (NGPUADD2) and DarwinBoot publishes
 * it as /chosen/memory-map GpuAddon. NativeRamBlock exposes that buffer through
 * native_ram_block_gpu_addon(); the shared NGPUADD2 parser lives in
 * package/Tb710fuA750/Tb710fuAddon.c. Only an in-memory decompressed image is
 * kept here; the driver reads it into its own buffer for validation.
 */
#include "Tb710fuAddon.h"
#include <kern/kalloc.h>
#include <libkern/zlib.h>
#include <mach/vm_types.h>
#include <string.h>

extern int native_ram_block_gpu_addon(const uint8_t **data, uint64_t *bytes) __attribute__((weak_import));

#define TB710FU_FW_ZALLOC_PREFIX 16u

struct tb710fu_fw_handle {
    uint8_t *bytes;
    uint64_t size;
};

static voidpf
fw_zalloc(voidpf opaque, uInt items, uInt size)
{
    (void)opaque;
    const uint64_t bytes = (uint64_t)items * size;
    if (!bytes || bytes > TB710FU_ADDON_MAX_BYTES) {
        return Z_NULL;
    }
    const size_t total = (size_t)bytes + TB710FU_FW_ZALLOC_PREFIX;
    uint8_t *block = (uint8_t *)kalloc_data(total, Z_WAITOK | Z_ZERO);
    if (!block) {
        return Z_NULL;
    }
    memcpy(block, &total, sizeof(total));
    return block + TB710FU_FW_ZALLOC_PREFIX;
}

static void
fw_zfree(voidpf opaque, voidpf address)
{
    (void)opaque;
    if (!address) {
        return;
    }
    uint8_t *block = (uint8_t *)address - TB710FU_FW_ZALLOC_PREFIX;
    size_t total = 0;
    memcpy(&total, block, sizeof(total));
    kfree_data(block, total);
}

static int
fw_inflate(uint8_t *to, uint64_t to_bytes, const uint8_t *from, uint64_t from_bytes)
{
    if (!to || !from || !to_bytes || !from_bytes ||
        to_bytes > TB710FU_ADDON_MAX_BYTES || from_bytes > TB710FU_ADDON_MAX_BYTES) {
        return TB710FU_ADDON_INFLATE;
    }
    z_stream stream;
    memset(&stream, 0, sizeof(stream));
    stream.next_in = (Bytef *)(uintptr_t)from;
    stream.avail_in = (uInt)from_bytes;
    stream.next_out = to;
    stream.avail_out = (uInt)to_bytes;
    stream.zalloc = fw_zalloc;
    stream.zfree = fw_zfree;
    stream.opaque = NULL;
    if (inflateInit(&stream) != Z_OK) {
        return TB710FU_ADDON_INFLATE;
    }
    const int rc = inflate(&stream, Z_FINISH);
    const int ok = (rc == Z_STREAM_END && stream.total_out == to_bytes && stream.avail_in == 0);
    inflateEnd(&stream);
    return ok ? TB710FU_ADDON_OK : TB710FU_ADDON_INFLATE;
}

int
tb710fu_fw_open_addon_path(const char *path, void **handle, uint64_t *size)
{
    if (!path || !handle || !size) {
        return -1;
    }
    *handle = NULL;
    *size = 0;
    if (!native_ram_block_gpu_addon) {
        return -1;
    }
    const uint8_t *addon = NULL;
    uint64_t addon_bytes = 0;
    if (!native_ram_block_gpu_addon(&addon, &addon_bytes) || !addon ||
        addon_bytes < TB710FU_ADDON_HEADER) {
        return -1;
    }
    Tb710fuAddonEntry entry;
    memset(&entry, 0, sizeof(entry));
    const int found = tb710fu_addon_find(addon, addon_bytes, path, &entry);
    if (found != TB710FU_ADDON_OK || !entry.size || entry.size > TB710FU_ADDON_MAX_BYTES) {
        return found == TB710FU_ADDON_OK ? TB710FU_ADDON_BAD_SIZE : found;
    }
    struct tb710fu_fw_handle *fw = (struct tb710fu_fw_handle *)kalloc_data(
        sizeof(*fw), Z_WAITOK | Z_ZERO);
    if (!fw) {
        return TB710FU_ADDON_NO_MEM;
    }
    fw->bytes = (uint8_t *)kalloc_data((size_t)entry.size, Z_WAITOK);
    if (!fw->bytes) {
        kfree_data(fw, sizeof(*fw));
        return TB710FU_ADDON_NO_MEM;
    }
    const int inflate_rc = fw_inflate(fw->bytes, entry.size, entry.packed, entry.packed_bytes);
    if (inflate_rc != TB710FU_ADDON_OK) {
        kfree_data(fw->bytes, (size_t)entry.size);
        kfree_data(fw, sizeof(*fw));
        return inflate_rc;
    }
    fw->size = entry.size;
    *handle = fw;
    *size = entry.size;
    return 0;
}

int
tb710fu_fw_read(void *handle, uint64_t offset, void *to, size_t length)
{
    const struct tb710fu_fw_handle *fw = (const struct tb710fu_fw_handle *)handle;
    if (!fw || !to || offset > fw->size || length > fw->size - offset) {
        return -1;
    }
    memcpy(to, fw->bytes + offset, length);
    return 0;
}

void
tb710fu_fw_close(void *handle)
{
    struct tb710fu_fw_handle *fw = (struct tb710fu_fw_handle *)handle;
    if (!fw) {
        return;
    }
    if (fw->bytes) {
        kfree_data(fw->bytes, (size_t)fw->size);
    }
    kfree_data(fw, sizeof(*fw));
}
