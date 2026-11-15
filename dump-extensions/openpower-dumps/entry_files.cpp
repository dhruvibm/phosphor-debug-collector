#include "entry_files.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <regex>
#include <stdexcept>
#include <system_error>

namespace openpower::dump::storage
{
namespace
{
bool knownType(uint32_t id)
{
    switch (id & DUMP_ID_TYPE_MASK)
    {
        case HARDWARE_DUMP_ID_PREFIX:
        case HOSTBOOT_DUMP_ID_PREFIX:
        case SBE_DUMP_ID_PREFIX:
        case MSBE_DUMP_ID_PREFIX:
        case SYSTEM_DUMP_ID_PREFIX:
        case RESOURCE_DUMP_ID_PREFIX:
            return (id & DUMP_ID_VALUE_MASK) != 0;
        default:
            return false;
    }
}
} // namespace

std::optional<uint32_t> parseEntryId(std::string_view text)
{
    if (text.size() != 8)
        return std::nullopt;
    uint32_t id{};
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), id, 16);
    if (error != std::errc{} || end != text.data() + text.size() ||
        !knownType(id))
        return std::nullopt;
    return id;
}

std::optional<DumpFile> parseDumpFile(const std::filesystem::path& path)
{
    static const std::regex pattern(
        R"((SYSDUMP|RSCDUMP)\.[a-zA-Z0-9]+\.([0-9a-fA-F]{8})\.([0-9]{14}))");
    std::smatch match;
    const auto name = path.filename().string();
    if (!std::regex_match(name, match, pattern))
        return std::nullopt;
    const auto id = parseEntryId(match[2].str());
    const auto parentId = parseEntryId(path.parent_path().filename().string());
    if (!id || parentId != id ||
        (match[1].str() == "RSCDUMP") !=
            ((*id & DUMP_ID_TYPE_MASK) == RESOURCE_DUMP_ID_PREFIX))
        return std::nullopt;
    std::error_code error;
    if (!std::filesystem::is_regular_file(
            std::filesystem::symlink_status(path, error)) ||
        error ||
        std::filesystem::is_symlink(
            std::filesystem::symlink_status(path.parent_path(), error)) ||
        error)
        return std::nullopt;
    const auto time = match[3].str();
    std::tm tm{};
    if (std::sscanf(time.c_str(), "%4d%2d%2d%2d%2d%2d", &tm.tm_year, &tm.tm_mon,
                    &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return std::nullopt;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    const auto epoch = ::timegm(&tm);
    std::tm normalized{};
    if (epoch < 0 || ::gmtime_r(&epoch, &normalized) == nullptr)
        return std::nullopt;
    char rendered[15]{};
    if (std::strftime(rendered, sizeof(rendered), "%Y%m%d%H%M%S",
                      &normalized) == 0 ||
        time != rendered)
        return std::nullopt;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0)
        return std::nullopt;
    return DumpFile{*id, static_cast<uint64_t>(epoch) * 1000000, size, path};
}

std::optional<DumpFile> findDumpFile(const std::filesystem::path& directory)
{
    std::optional<DumpFile> result;
    for (const auto& item : std::filesystem::directory_iterator(directory))
    {
        if (auto file = parseDumpFile(item.path()))
        {
            if (result)
                throw std::runtime_error("multiple final dump files");
            result = std::move(file);
        }
    }
    return result;
}

} // namespace openpower::dump::storage
