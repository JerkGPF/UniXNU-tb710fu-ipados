// SPDX-License-Identifier: BSD-2-Clause-Patent
// Cache maintenance for the VPU/GPU memory paths on this Apple arm64 kernel.
//
// XNU is built with __ARM_COHERENT_IO__ and APPLE_ARM64_ARCH_FAMILY, so
// IOMemoryDescriptor::performOperation(kIOMemoryIncoherentIOFlush) and
// FlushPoC_DcacheRegion are compiled into no-ops. The Iris VPU and the Adreno
// GPU are not coherent with the CPU caches here: the CPU reads stale zeros from
// a capture buffer unless it invalidates it, and the compositor reads stale
// zeros from a pixel buffer unless the CPU write is cleaned. Use real dc
// operations with bounded preemption-disabled runs (64 pages per DSB pair), as
// the Adreno driver does for its own buffers.
#pragma once
#include <stdint.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/cpu_data.h>
#include <machine/machine_routines.h>

extern "C" {
vm_offset_t phystokv(uint64_t pa);
boolean_t pmap_valid_address(uint64_t pa);
}

namespace iris {
enum CacheOperation { CacheOpClean, CacheOpCleanInvalidate, CacheOpInvalidate };

inline void cacheMaintainRange(uintptr_t start, uint64_t bytes, CacheOperation op) {
    if (!bytes || bytes > UINTPTR_MAX - start) return;
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = (uintptr_t)4u << ((ctr >> 16) & 15u);
    if (!line || line > 4096u || (line & (line - 1u))) return;
    const uintptr_t first = start & ~(line - 1u);
    const uintptr_t end = (start + bytes + line - 1u) & ~(line - 1u);
    if (end <= first) return;
    for (uintptr_t address = first; address < end;) {
        const uintptr_t stop = (end - address) > 64u * 4096u ? address + 64u * 4096u : end;
        disable_preemption();
        __asm__ volatile("dsb sy" ::: "memory");
        for (; address < stop; address += line) {
            if (op == CacheOpClean) __asm__ volatile("dc cvac, %0" :: "r"(address) : "memory");
            else if (op == CacheOpCleanInvalidate) __asm__ volatile("dc civac, %0" :: "r"(address) : "memory");
            else __asm__ volatile("dc ivac, %0" :: "r"(address) : "memory");
        }
        __asm__ volatile("dsb sy" ::: "memory");
        enable_preemption();
    }
}

inline void cacheClean(const void *base, uint64_t bytes) {
    cacheMaintainRange(reinterpret_cast<uintptr_t>(base), bytes, CacheOpClean);
}
inline void cacheCleanInvalidate(const void *base, uint64_t bytes) {
    cacheMaintainRange(reinterpret_cast<uintptr_t>(base), bytes, CacheOpCleanInvalidate);
}
inline void cacheInvalidate(const void *base, uint64_t bytes) {
    cacheMaintainRange(reinterpret_cast<uintptr_t>(base), bytes, CacheOpInvalidate);
}

// Guest or kernel memory described by an IOMemoryDescriptor (which may have no
// kernel VA of its own): walk the physical segments and maintain the kernel
// alias of each DRAM page. Non-DRAM pages (device memory) are skipped.
inline bool cacheMaintainDescriptor(IOMemoryDescriptor *memory, uint64_t offset, uint64_t length, CacheOperation op) {
    if (!memory || !length) return false;
    for (uint64_t done = 0; done < length;) {
        IOByteCount segment = 0;
        const addr64_t pa = memory->getPhysicalSegment(offset + done, &segment, kIOMemoryMapperNone);
        if (!pa || !segment) return false;
        if (segment > length - done) segment = length - done;
        for (uint64_t at = 0; at < segment;) {
            const uint64_t page = (pa + at) & ~UINT64_C(4095);
            const uint64_t inPage = (pa + at) & 4095u;
            const uint64_t pageBytes = 4096u - inPage;
            const uint64_t chunk = pageBytes < segment - at ? pageBytes : segment - at;
            if (pmap_valid_address(page)) {
                const vm_offset_t alias = phystokv(page);
                if (alias) cacheMaintainRange(static_cast<uintptr_t>(alias) + inPage, chunk, op);
            }
            at += chunk;
        }
        done += segment;
    }
    return true;
}

// Copy bytes the CPU wrote to a DMA target and clean them on the same core.
inline void copyAndClean(uint8_t *dst, const uint8_t *src, uint64_t bytes) {
    constexpr uint64_t chunkBytes = 256u * 1024u;
    for (uint64_t at = 0; at < bytes;) {
        const uint64_t n = bytes - at < chunkBytes ? bytes - at : chunkBytes;
        disable_preemption();
        __builtin_memcpy(dst + at, src + at, n);
        cacheMaintainRange(reinterpret_cast<uintptr_t>(dst + at), n, CacheOpClean);
        enable_preemption();
        at += n;
    }
}
}
