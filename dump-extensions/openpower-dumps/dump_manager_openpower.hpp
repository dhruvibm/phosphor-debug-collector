#pragma once

#include "dump_manager.hpp"
#include "dump_utils.hpp"

#include <sdbusplus/bus.hpp>
#include <sdbusplus/server/interface.hpp>
#include <sdbusplus/server/object.hpp>
#include <xyz/openbmc_project/Dump/Create/server.hpp>

#include <filesystem>

namespace openpower::dump
{
using OpDumpIfaces = sdbusplus::server::object_t<
    sdbusplus::xyz::openbmc_project::Dump::server::Create>;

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
    void reconcile();
    void scheduleRetry();
    sdbusplus::server::interface_t collectionInterface;
    phosphor::dump::EventPtr eventLoop;
    std::filesystem::path dumpRoot;
    sd_event_source* retrySource = nullptr;
    bool allocatorReady = false;
};
} // namespace openpower::dump
