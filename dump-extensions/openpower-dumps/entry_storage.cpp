#include "entry_storage.hpp"

#include "dump_metadata.hpp"

#include <fcntl.h>
#include <sys/stat.h>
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
class Descriptor
{
  public:
    explicit Descriptor(int value) : value(value)
    {
        if (value < 0)
            throw std::system_error(errno, std::generic_category(),
                                    "open dump metadata");
    }
    ~Descriptor()
    {
        ::close(value);
    }
    int get() const
    {
        return value;
    }

  private:
    int value;
};
} // namespace

uint64_t unsignedValue(const nlohmann::json& value, const char* key,
                       uint64_t maximum)
{
    const auto& number = value.at(key);
    if ((!number.is_number_unsigned() && !number.is_number_integer()) ||
        (number.is_number_integer() && !number.is_number_unsigned() &&
         number.get<int64_t>() < 0))
        throw std::runtime_error("invalid unsigned dump metadata field");
    const auto result = number.get<uint64_t>();
    if (result > maximum)
        throw std::runtime_error("dump metadata field is out of range");
    return result;
}

void syncFile(const std::filesystem::path& path, uint64_t expectedSize)
{
    Descriptor fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat attributes{};
    if (::fstat(fd.get(), &attributes) != 0 || !S_ISREG(attributes.st_mode) ||
        attributes.st_size < 0 ||
        static_cast<uint64_t>(attributes.st_size) != expectedSize)
        throw std::runtime_error("dump artifact changed before commit");
    if (::fsync(fd.get()) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "sync dump artifact");
}

void syncDirectory(const std::filesystem::path& directory)
{
    Descriptor fd(::open(directory.c_str(),
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (::fsync(fd.get()) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "sync dump directory");
}

void writeJson(const std::filesystem::path& path, const nlohmann::json& value)
{
    if (std::filesystem::is_symlink(
            std::filesystem::symlink_status(path.parent_path())) ||
        std::filesystem::is_symlink(
            std::filesystem::symlink_status(path.parent_path().parent_path())))
        throw std::runtime_error("metadata parent is a symlink");
    phosphor::dump::writeJsonAtomically(path, value);
}

nlohmann::json readJson(const std::filesystem::path& path)
{
    if (std::filesystem::is_symlink(
            std::filesystem::symlink_status(path.parent_path())) ||
        !std::filesystem::is_regular_file(
            std::filesystem::symlink_status(path)))
        throw std::runtime_error("metadata is not a regular file");
    std::ifstream input(path);
    if (!input)
        throw std::runtime_error("cannot read dump metadata");
    return nlohmann::json::parse(input);
}

uint32_t readHighWater(const std::filesystem::path& root)
{
    const auto path = root / ".allocator.json";
    if (!std::filesystem::exists(std::filesystem::symlink_status(path)))
        return 0;
    const auto json = readJson(path);
    const auto value = unsignedValue(json, "lastEntryId", DUMP_ID_VALUE_MASK);
    if (unsignedValue(json, "version", UINT32_MAX) != 1 ||
        value > DUMP_ID_VALUE_MASK)
        throw std::runtime_error("invalid dump allocator metadata");
    return static_cast<uint32_t>(value);
}

void writeHighWater(const std::filesystem::path& root, uint32_t value)
{
    if (value > DUMP_ID_VALUE_MASK)
        throw std::runtime_error("dump identifier space exhausted");
    writeJson(root / ".allocator.json",
              {{"version", 1}, {"lastEntryId", value}});
}
} // namespace openpower::dump::storage
