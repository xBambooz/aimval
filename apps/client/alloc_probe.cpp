#include "alloc_probe.hpp"

#include <atomic>
#include <cstdlib>
#include <limits>
#include <new>

#ifdef _MSC_VER
#include <malloc.h>
#endif

namespace {

std::atomic<std::uint64_t> g_alloc_count{0};
std::atomic<std::uint64_t> g_alloc_bytes{0};
std::atomic<std::uint64_t> g_free_count{0};

void* alloc_unaligned(std::size_t size)
{
    const std::size_t actual = size == 0 ? 1 : size;
    for (;;) {
        if (void* ptr = std::malloc(actual)) {
            g_alloc_count.fetch_add(1, std::memory_order_relaxed);
            g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
            return ptr;
        }
        const auto handler = std::get_new_handler();
        if (!handler) {
            throw std::bad_alloc();
        }
        handler();
    }
}

void* alloc_aligned_impl(std::size_t size, std::size_t alignment) noexcept
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return nullptr;
    }
    const std::size_t actual_align = alignment < sizeof(void*) ? sizeof(void*) : alignment;
    const std::size_t actual_size = size == 0 ? 1 : size;
#ifdef _MSC_VER
    return _aligned_malloc(actual_size, actual_align);
#else
    const std::size_t rem = actual_size % actual_align;
    if (rem != 0 && actual_size > (std::numeric_limits<std::size_t>::max)() - (actual_align - rem)) {
        return nullptr;
    }
    const std::size_t rounded = rem == 0 ? actual_size : actual_size + (actual_align - rem);
    return std::aligned_alloc(actual_align, rounded);
#endif
}

void* alloc_aligned(std::size_t size, std::align_val_t align)
{
    const auto alignment = static_cast<std::size_t>(align);
    for (;;) {
        if (void* ptr = alloc_aligned_impl(size, alignment)) {
            g_alloc_count.fetch_add(1, std::memory_order_relaxed);
            g_alloc_bytes.fetch_add(size, std::memory_order_relaxed);
            return ptr;
        }
        if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
            throw std::bad_alloc();
        }
        const auto handler = std::get_new_handler();
        if (!handler) {
            throw std::bad_alloc();
        }
        handler();
    }
}

void free_unaligned(void* ptr) noexcept
{
    if (!ptr) {
        return;
    }
    g_free_count.fetch_add(1, std::memory_order_relaxed);
    std::free(ptr);
}

void free_aligned(void* ptr) noexcept
{
    if (!ptr) {
        return;
    }
    g_free_count.fetch_add(1, std::memory_order_relaxed);
#ifdef _MSC_VER
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

}  // namespace

namespace av {

AllocSnapshot take_alloc_snapshot() noexcept
{
    return {
        g_alloc_count.load(std::memory_order_acquire),
        g_alloc_bytes.load(std::memory_order_acquire),
        g_free_count.load(std::memory_order_acquire),
    };
}

}  // namespace av

void* operator new(std::size_t size)
{
    return alloc_unaligned(size);
}

void* operator new[](std::size_t size)
{
    return alloc_unaligned(size);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return alloc_unaligned(size);
    } catch (...) {
        return nullptr;
    }
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return alloc_unaligned(size);
    } catch (...) {
        return nullptr;
    }
}

void* operator new(std::size_t size, std::align_val_t align)
{
    return alloc_aligned(size, align);
}

void* operator new[](std::size_t size, std::align_val_t align)
{
    return alloc_aligned(size, align);
}

void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    try {
        return alloc_aligned(size, align);
    } catch (...) {
        return nullptr;
    }
}

void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    try {
        return alloc_aligned(size, align);
    } catch (...) {
        return nullptr;
    }
}

void operator delete(void* ptr) noexcept
{
    free_unaligned(ptr);
}

void operator delete[](void* ptr) noexcept
{
    free_unaligned(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    free_unaligned(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept
{
    free_unaligned(ptr);
}

void operator delete(void* ptr, const std::nothrow_t&) noexcept
{
    free_unaligned(ptr);
}

void operator delete[](void* ptr, const std::nothrow_t&) noexcept
{
    free_unaligned(ptr);
}

void operator delete(void* ptr, std::align_val_t) noexcept
{
    free_aligned(ptr);
}

void operator delete[](void* ptr, std::align_val_t) noexcept
{
    free_aligned(ptr);
}

void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
    free_aligned(ptr);
}

void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
    free_aligned(ptr);
}

void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    free_aligned(ptr);
}

void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    free_aligned(ptr);
}
