/** Check OS run identities and the actual running-image fingerprint. */
#include "core/files/FileFingerprint.h"
#include "core/files/RunIdentity.h"
#include "core/files/WindowsHandleGuard.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace {

struct MockWin32HandleTraits {
    inline static int close_calls = 0;
    inline static int invalid_close_notifications = 0;
    inline static bool next_close_succeeds = true;
    inline static void* last_closed = nullptr;

    static void reset_counters() noexcept
    {
        close_calls = 0;
        invalid_close_notifications = 0;
        next_close_succeeds = true;
        last_closed = nullptr;
    }

    static void* invalid_value() noexcept
    {
        return reinterpret_cast<void*>(static_cast<std::intptr_t>(-1));
    }

    static bool close_raw(void* h) noexcept
    {
        ++close_calls;
        last_closed = h;
        return next_close_succeeds;
    }

    static void on_invalid_close() noexcept { ++invalid_close_notifications; }
};

struct MockLocalAllocTraits {
    inline static int free_calls = 0;
    inline static void* last_freed = nullptr;

    static void reset_counters() noexcept
    {
        free_calls = 0;
        last_freed = nullptr;
    }

    static void free_raw(void* ptr) noexcept
    {
        ++free_calls;
        last_freed = ptr;
    }
};

void check_windows_handle_guards()
{
    using Guard = arch::core::windows::BasicOwnedHandle<void*, MockWin32HandleTraits>;
    using LocalGuard = arch::core::windows::BasicLocalAllocation<MockLocalAllocTraits>;

    int token_a = 11;
    int token_b = 22;

    // 1. Both INVALID_HANDLE_VALUE and nullptr must be treated as unowned sentinels.
    MockWin32HandleTraits::reset_counters();
    {
        Guard default_invalid;
        Guard explicit_null(nullptr);
        if (default_invalid.valid() || explicit_null.valid())
            throw std::runtime_error("Invalid or null Win32 handle reported as valid");
    }
    if (MockWin32HandleTraits::close_calls != 0)
        throw std::runtime_error("Destructor closed an unowned sentinel handle");

    // 2. Calling close_checked() on nullptr must reject without invoking close_raw.
    MockWin32HandleTraits::reset_counters();
    {
        Guard failed_open_token(nullptr);
        bool threw = false;
        try {
            failed_open_token.close_checked();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        if (!threw || MockWin32HandleTraits::close_calls != 0
            || MockWin32HandleTraits::invalid_close_notifications != 1) {
            throw std::runtime_error("Null handle close_checked contract violated");
        }
    }

    // 3. A failed OS close must release ownership first so catch/destructor never double-close.
    MockWin32HandleTraits::reset_counters();
    MockWin32HandleTraits::next_close_succeeds = false;
    {
        Guard writer(&token_a);
        bool threw = false;
        try {
            writer.close_checked();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        if (!threw || writer.valid() || MockWin32HandleTraits::close_calls != 1
            || MockWin32HandleTraits::last_closed != &token_a) {
            throw std::runtime_error("Failed close_checked did not disarm handle before throwing");
        }
    }
    if (MockWin32HandleTraits::close_calls != 1)
        throw std::runtime_error("Destructor double-closed a handle after close_checked failed");

    // 4. DuplicateHandle failure leaves identity.value == nullptr; rollback must select writer.
    MockWin32HandleTraits::reset_counters();
    {
        Guard writer(&token_a);
        Guard identity(nullptr);
        void* rollback = arch::core::windows::select_rollback_handle(identity, writer);
        if (rollback != &token_a)
            throw std::runtime_error("Rollback handle failed to fall back past nullptr identity");

        Guard dup_identity(&token_b);
        writer.close_checked();
        if (arch::core::windows::select_rollback_handle(dup_identity, writer) != &token_b)
            throw std::runtime_error("Rollback handle did not prefer valid identity after writer close");
    }
    if (MockWin32HandleTraits::close_calls != 2)
        throw std::runtime_error("Expected exactly one close per owned handle");

    // 5. LocalAllocation RAII frees non-null security buffer even when allocation unwinds.
    MockLocalAllocTraits::reset_counters();
    bool unwound = false;
    try {
        LocalGuard descriptor(&token_a);
        throw std::bad_alloc();
    } catch (const std::bad_alloc&) {
        unwound = true;
    }
    if (!unwound || MockLocalAllocTraits::free_calls != 1
        || MockLocalAllocTraits::last_freed != &token_a) {
        throw std::runtime_error("BasicLocalAllocation leaked or double-freed on exception unwind");
    }
}

} // namespace

int main(int argc, char** argv)
{
    try {
        // A parent can rename/replace the launch path before the first digest.
        if (argc == 2 && std::string(argv[1]) == "--fingerprint-before") {
            std::cout << "READY" << std::endl;
            std::string resume;
            std::getline(std::cin, resume);
            const auto& digest = arch::core::running_executable_sha256();
            std::cout << "DIGEST " << digest << std::endl;
            if (arch::core::running_executable_sha256() != digest)
                throw std::runtime_error("Cached running-image digest changed");
            return 0;
        }
        if (argc != 1) throw std::runtime_error("Unexpected test argument");
        std::unordered_set<std::string> identities;
        for (int i = 0; i < 16; ++i) {
            const auto id = arch::core::new_run_identity();
            if (!arch::core::valid_run_identity(id) || !identities.insert(id).second)
                throw std::runtime_error("Invalid or repeated run identity");
        }
        const auto& digest = arch::core::running_executable_sha256();
        if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos)
            throw std::runtime_error("Missing running-image SHA-256");
        if (arch::core::string_sha256("abc") !=
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
            throw std::runtime_error("SHA-256 reference mismatch");
        if (std::string(arch::core::running_executable_source()) == "unknown")
            throw std::runtime_error("Missing running-image source");
        check_windows_handle_guards();
        std::cout << "PLATFORM_FILES_PASS source=" << arch::core::running_executable_source()
                  << " sha256=" << digest << std::endl;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
