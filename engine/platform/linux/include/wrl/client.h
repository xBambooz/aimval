#pragma once

#include <unknwn.h>

#include <cstddef>
#include <utility>

// The part of WRL's ComPtr the renderer uses. DXVK Native does not ship one.
namespace Microsoft::WRL {

template<class T>
class ComPtr {
public:
    using InterfaceType = T;

    ComPtr() noexcept = default;
    ComPtr(std::nullptr_t) noexcept {}
    ComPtr(T* other) noexcept : ptr_(other) { add_ref(); }
    ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) { add_ref(); }
    ComPtr(ComPtr&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
    template<class U>
    ComPtr(const ComPtr<U>& other) noexcept : ptr_(other.Get()) { add_ref(); }
    ~ComPtr() { Reset(); }

    ComPtr& operator=(std::nullptr_t) noexcept { Reset(); return *this; }
    ComPtr& operator=(T* other) noexcept { ComPtr(other).Swap(*this); return *this; }
    ComPtr& operator=(const ComPtr& other) noexcept { ComPtr(other).Swap(*this); return *this; }
    ComPtr& operator=(ComPtr&& other) noexcept { ComPtr(std::move(other)).Swap(*this); return *this; }

    [[nodiscard]] T* Get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }
    T** operator&() noexcept { return ReleaseAndGetAddressOf(); }

    [[nodiscard]] T* const* GetAddressOf() const noexcept { return &ptr_; }
    [[nodiscard]] T** GetAddressOf() noexcept { return &ptr_; }
    T** ReleaseAndGetAddressOf() noexcept { Reset(); return &ptr_; }

    unsigned long Reset() noexcept
    {
        T* old = std::exchange(ptr_, nullptr);
        return old ? old->Release() : 0;
    }
    void Attach(T* other) noexcept { Reset(); ptr_ = other; }
    [[nodiscard]] T* Detach() noexcept { return std::exchange(ptr_, nullptr); }
    void Swap(ComPtr& other) noexcept { std::swap(ptr_, other.ptr_); }

    HRESULT CopyTo(T** out) const noexcept
    {
        add_ref();
        *out = ptr_;
        return S_OK;
    }
    template<class U>
    HRESULT As(U** out) const noexcept
    {
        return ptr_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out));
    }
    template<class U>
    HRESULT As(ComPtr<U>* out) const noexcept { return As(out->ReleaseAndGetAddressOf()); }

private:
    void add_ref() const noexcept { if (ptr_) ptr_->AddRef(); }
    T* ptr_{};
};

template<class T, class U>
bool operator==(const ComPtr<T>& a, const ComPtr<U>& b) noexcept { return a.Get() == b.Get(); }
template<class T>
bool operator==(const ComPtr<T>& a, std::nullptr_t) noexcept { return !a.Get(); }
template<class T>
bool operator==(const ComPtr<T>& a, const T* b) noexcept { return a.Get() == b; }

}
