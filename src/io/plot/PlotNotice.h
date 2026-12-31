/**
 * Optional observation of a formal Plotfile by a managed Studio process.
 * The producer fingerprints its closed temporary file before publication.
 * The console record is emitted only after the same file was renamed. No
 * notification error can reject a physical step or reissue an output index.
 */
#pragma once

#include "core/files/FileFingerprint.h"
#include "core/files/RunIdentity.h"
#include "data/ProvenanceTypes.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>

namespace io::plot_notice {

inline const char* owner(int index) noexcept
{
    const char* job = index >= 0 ? std::getenv("ARCH_STUDIO_RUN_ID") : nullptr;
    return job && arch::core::valid_run_identity(job) ? job : nullptr;
}

inline std::string prepare(const std::filesystem::path& closed, const std::string& published,
                           const PlotSourceIdentity* id, int index, double time) noexcept
{
    try {
        const char* job = owner(index);
        if (!job || !id || !id->formal) return {};
        const auto path = std::filesystem::path(published).generic_u8string();
        if (path.empty() || path.size() > 2048) return {};
        const auto bytes = std::filesystem::file_size(closed);
        // Large files remain usable outside the bounded Studio reader.
        const auto digest = bytes > 64u * 1024u * 1024u
            ? std::string("-") : arch::core::file_sha256(closed.string());
        char seconds[64];
        const auto stamp = std::to_chars(seconds, seconds + sizeof seconds, time,
            std::chars_format::general, std::numeric_limits<double>::max_digits10);
        if (stamp.ec != std::errc{}) return {};

        // One ASCII line. Encode the path as UTF-8 hex so spaces and control
        // characters cannot change the grammar or create another record.
        std::string record = "\n[ARCH-PLT-1] ";
        record += job;
        record += " " + id->run_id + " " + std::to_string(index) + " " + std::string(seconds, stamp.ptr)
            + " " + std::to_string(bytes) + " " + digest + " " + id->raw_config_sha256
            + " " + id->binary_sha256 + " " + id->effective_config_sha256 + " ";
        constexpr char hex[] = "0123456789abcdef";
        for (const unsigned char c : path) {
            record.push_back(hex[c >> 4]);
            record.push_back(hex[c & 15]);
        }
        record.push_back('\n');
        return record;
    } catch (...) {
        return {};
    }
}

inline void report(const std::string& record) noexcept
{
    if (record.empty()) return;
    std::fwrite(record.data(), 1, record.size(), stdout);
    std::fflush(stdout);
}

} // namespace io::plot_notice
