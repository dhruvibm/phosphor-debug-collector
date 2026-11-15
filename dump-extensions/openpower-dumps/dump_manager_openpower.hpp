#pragma once

#include "dump_manager.hpp"
#include "dump_utils.hpp"
#include "watch.hpp"

#include <sdbusplus/bus.hpp>
#include <sdbusplus/server/interface.hpp>
#include <sdbusplus/server/object.hpp>
#include <xyz/openbmc_project/Dump/Create/server.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <set>

namespace openpower::dump
{
using OpDumpIfaces = sdbusplus::server::object_t<
    sdbusplus::xyz::openbmc_project::Dump::server::Create>;
using UserMap = phosphor::dump::inotify::UserMap;
using Watch = phosphor::dump::inotify::Watch;

/** @brief Own local entry reservations and observe final dump publication. */
class Manager :
    virtual public OpDumpIfaces,
    virtual public phosphor::dump::Manager
{
  public:
    Manager() = delete;
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;
    Manager(Manager&&) = delete;
    Manager& operator=(Manager&&) = delete;
    ~Manager() override;

    Manager(sdbusplus::bus_t& bus, const phosphor::dump::EventPtr& event,
            const char* path, const std::string& baseEntryPath,
            const std::filesystem::path& filePath);
    void restore() override;
    sdbusplus::object_path createDump(
        phosphor::dump::DumpCreateParams params) override;

  private:
    void updateEntry(const std::filesystem::path& fullPath);
    void watchDirectory(const std::filesystem::path& directory);
    void reconcile();
    void observe(const UserMap& events);
    void scheduleRetry();
    sdbusplus::server::interface_t collectionInterface;
    phosphor::dump::EventPtr eventLoop;
    std::filesystem::path dumpRoot;
    Watch dumpWatch;
    std::map<std::filesystem::path, std::unique_ptr<Watch>> childWatchMap;
    std::set<std::filesystem::path> staleWatches;
    sd_event_source* retrySource = nullptr;
    bool allocatorReady = false;
};
} // namespace openpower::dump
