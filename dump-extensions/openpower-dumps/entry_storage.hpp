#pragma once

#include "entry_files.hpp"

#include <nlohmann/json.hpp>

namespace openpower::dump::storage
{
uint64_t unsignedValue(const nlohmann::json& value, const char* key,
                       uint64_t maximum = UINT64_MAX);
void syncFile(const std::filesystem::path& path, uint64_t expectedSize);
void syncDirectory(const std::filesystem::path& directory);
void writeJson(const std::filesystem::path& path, const nlohmann::json& value);
nlohmann::json readJson(const std::filesystem::path& path);
uint32_t readHighWater(const std::filesystem::path& root);
void writeHighWater(const std::filesystem::path& root, uint32_t value);
} // namespace openpower::dump::storage
