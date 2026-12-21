/**
 * @file WindowsHandleGuard.h
 * @brief Dual-sentinel Win32 handle and LocalAlloc RAII guards with single-close ownership.
 *
 * Win32 APIs split invalid handle sentinels across nullptr (OpenProcessToken,
 * DuplicateHandle) and INVALID_HANDLE_VALUE (CreateFileW). Both sentinels must
 * be treated as unowned, and an explicit close_checked() must release ownership
 * before invoking the OS closer so a failed close never double-closes on unwind.
 */
#pragma once

#include <stdexcept>
#include <utility>

namespace arch::core::windows {

template <class HandleType, class Traits>
struct BasicOwnedHandle {
    HandleType value = Traits::invalid_value();

    explicit BasicOwnedHandle(HandleType h = Traits::invalid_value()) noexcept : value(h) {}
    BasicOwnedHandle(const BasicOwnedHandle&) = delete;
    BasicOwnedHandle& operator=(const BasicOwnedHandle&) = delete;
    BasicOwnedHandle(BasicOwnedHandle&& other) noexcept
        : value(std::exchange(other.value, Traits::invalid_value())) {}
    BasicOwnedHandle& operator=(BasicOwnedHandle&& other) noexcept
    {
        if (this != &other) {
            reset();
            value = std::exchange(other.value, Traits::invalid_value());
        }
        return *this;
    }

    ~BasicOwnedHandle() noexcept { reset(); }

    static bool valid_raw(HandleType h) noexcept
    {
        return h != nullptr && h != Traits::invalid_value();
    }

    bool valid() const noexcept { return valid_raw(value); }

    void reset() noexcept
    {
        const HandleType h = std::exchange(value, Traits::invalid_value());
        if (valid_raw(h)) (void)Traits::close_raw(h);
    }

    void close_checked()
    {
        if (!valid()) {
            Traits::on_invalid_close();
            throw std::runtime_error("close");
        }
        const HandleType h = std::exchange(value, Traits::invalid_value());
        if (!Traits::close_raw(h)) throw std::runtime_error("close");
    }
};

template <class Traits>
struct BasicLocalAllocation {
    void* value = nullptr;

    BasicLocalAllocation() noexcept = default;
    explicit BasicLocalAllocation(void* ptr) noexcept : value(ptr) {}
    BasicLocalAllocation(const BasicLocalAllocation&) = delete;
    BasicLocalAllocation& operator=(const BasicLocalAllocation&) = delete;
    BasicLocalAllocation(BasicLocalAllocation&& other) noexcept
        : value(std::exchange(other.value, nullptr)) {}
    BasicLocalAllocation& operator=(BasicLocalAllocation&& other) noexcept
    {
        if (this != &other) {
            reset();
            value = std::exchange(other.value, nullptr);
        }
        return *this;
    }

    ~BasicLocalAllocation() noexcept { reset(); }

    void reset() noexcept
    {
        if (void* ptr = std::exchange(value, nullptr)) Traits::free_raw(ptr);
    }
};

template <class HandleGuard>
auto select_rollback_handle(const HandleGuard& primary, const HandleGuard& fallback) noexcept
{
    if (primary.valid()) return primary.value;
    if (fallback.valid()) return fallback.value;
    return decltype(primary.value){nullptr};
}

} // namespace arch::core::windows
