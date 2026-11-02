#pragma once

#include "op_dump_consts.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace openpower::dump::storage
{
struct DumpFile
{
    uint32_t id;
    uint64_t timestamp;
    uint64_t size;
    std::filesystem::path path;
};

std::optional<uint32_t> parseEntryId(std::string_view text);
std::optional<DumpFile> parseDumpFile(const std::filesystem::path& path);
std::optional<DumpFile> findDumpFile(const std::filesystem::path& directory);
} // namespace openpower::dump::storage
