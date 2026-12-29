#pragma once

#include "maicord/core/base.hpp"
#if defined(_WIN32)
#include "maicord/core/win32_kernel.hpp"
#include "maicord/core/win32_process.hpp"
#elif defined(__ANDROID__)
#include "maicord/sys/android/bionic.hpp"
#else
#include "maicord/sys/linux/libc.hpp"
#endif

// Blocks from the process heap, for objects that are allocated and freed one at a time and must not be a page
// each (use core/scratch_pages.hpp or virtual_memory.hpp for page-granular storage). On Windows these are
// HeapAlloc and HeapFree on the process heap, so a call site compiles to the same calls; on Linux malloc, calloc
// and free of the C library the image links.

namespace maicord {

// `bytes` of storage, zeroed when asked; null when memory is exhausted.
__forceinline void* heap_allocate(usize bytes, bool zeroed = false) noexcept {
#if defined(_WIN32)
    return HeapAlloc(process_heap(), zeroed ? HEAP_ZERO_MEMORY : 0, bytes);
#else
    return zeroed ? calloc(1, bytes) : malloc(bytes);
#endif
}

// Frees a block heap_allocate returned; null is accepted on Linux only, so test it first.
__forceinline void heap_free(void* block) noexcept {
#if defined(_WIN32)
    HeapFree(process_heap(), 0, block);
#else
    free(block);
#endif
}

// Sets the allocator up for a low working set: Windows enables the low-fragmentation heap for the process heap.
MAICORD_ANY_PROCESSOR __forceinline void heap_prepare() noexcept {
#if defined(_WIN32)
    u32 lfh = 2; // HeapLowFragmentation (HeapCompatibilityInformation)
    HeapSetInformation(process_heap(), HeapCompatibilityInformation, &lfh, sizeof(lfh));
#endif
}

// Hands the heap's free memory back to the system. On Windows it compacts the process heap and trims the working set;
// Linux calls malloc_trim (musl has none, so the call is skipped where the symbol did not resolve); Bionic purges its
// free pages through mallopt.
__forceinline void heap_trim() noexcept {
#if defined(_WIN32)
    HeapCompact(process_heap(), 0);
    SetProcessWorkingSetSize(current_process(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#elif defined(__ANDROID__)
    // Bionic's counterpart of malloc_trim (which it does not have): the pages of free blocks go back.
    mallopt(kMallocPurge, 0);
#else
    if (malloc_trim) malloc_trim(0);
#endif
}

} // namespace maicord
