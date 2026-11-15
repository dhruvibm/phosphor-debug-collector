#include "dump_metadata.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cerrno>
#include <format>
#include <system_error>

namespace phosphor::dump
{
namespace
{

class Descriptor
{
  public:
    explicit Descriptor(int value) : value(value)
    {
        if (value < 0)
        {
            throw std::system_error(errno, std::generic_category(), "open");
        }
    }
    ~Descriptor()
    {
        if (value >= 0)
        {
            close(value);
        }
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;

    int get() const
    {
        return value;
    }

    void finish()
    {
        const int fd = value;
        value = -1;
        if (close(fd) != 0)
        {
            throw std::system_error(errno, std::generic_category(), "close");
        }
    }

  private:
    int value;
};

void syncDirectory(const std::filesystem::path& path)
{
    Descriptor dir(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fsync(dir.get()) != 0)
    {
        throw std::system_error(errno, std::generic_category(),
                                "fsync directory");
    }
}

void ensureDirectory(const std::filesystem::path& path)
{
    if (path.empty() || std::filesystem::is_directory(path))
    {
        return;
    }
    auto parent = path.parent_path();
    if (parent.empty())
    {
        parent = ".";
    }
    ensureDirectory(parent);
    std::filesystem::create_directory(path);
    syncDirectory(parent);
}

} // namespace

void writeJsonAtomically(const std::filesystem::path& path,
                         const nlohmann::json& metadata)
{
    static std::atomic<uint64_t> sequence = 0;
    auto directory = path.parent_path();
    if (directory.empty())
    {
        directory = ".";
    }
    ensureDirectory(directory);
    auto temporary =
        directory / std::format(".{}.tmp.{}.{}", path.filename().string(),
                                getpid(), sequence.fetch_add(1));
    try
    {
        Descriptor fd(
            open(temporary.c_str(),
                 O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        const auto data = metadata.dump(4) + '\n';
        size_t position = 0;
        while (position < data.size())
        {
            const auto written =
                write(fd.get(), data.data() + position, data.size() - position);
            if (written < 0 && errno == EINTR)
            {
                continue;
            }
            if (written <= 0)
            {
                throw std::system_error(written < 0 ? errno : EIO,
                                        std::generic_category(),
                                        "write metadata");
            }
            position += static_cast<size_t>(written);
        }
        if (fsync(fd.get()) != 0)
        {
            throw std::system_error(errno, std::generic_category(),
                                    "fsync metadata");
        }
        fd.finish();
        std::filesystem::rename(temporary, path);
        try
        {
            syncDirectory(directory);
        }
        catch (const std::system_error& error)
        {
            throw MetadataDurabilityError(error.code());
        }
    }
    catch (...)
    {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

} // namespace phosphor::dump
