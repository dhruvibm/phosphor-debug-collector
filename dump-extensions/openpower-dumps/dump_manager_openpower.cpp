#include "dump_manager_openpower.hpp"

#include "dump_entry_factory.hpp"
#include "entry_storage.hpp"
#include "openpower_dump_entry.hpp"

#include <phosphor-logging/lg2.hpp>

#include <format>
#include <stdexcept>

namespace openpower::dump
{
namespace
{
constexpr auto collectionInterfaceName = "org.open_power.Dump.Collection";
const sdbusplus::vtable_t collectionVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_SIGNAL("Requested", "o", 0),
    SD_BUS_VTABLE_END,
};
constexpr uint64_t retryInterval = 5 * 1000000;
// sd-event can hold a directory FD for each new watch until the next event
// loop iteration. Limit that transient cost when restoring a large backlog.
constexpr size_t watchesPerPass = 64;
} // namespace

Manager::Manager(sdbusplus::bus_t& bus, const phosphor::dump::EventPtr& event,
                 const char* path, const std::string& baseEntryPath,
                 const std::filesystem::path& filePath) :
    OpDumpIfaces(bus, path), phosphor::dump::Manager(bus, path, baseEntryPath),
    collectionInterface(bus, path, collectionInterfaceName, collectionVtable,
                        this),
    eventLoop(sd_event_ref(event.get())), dumpRoot(filePath)
{
    collectionInterface.emit_added();
}

Manager::~Manager()
{
    sd_event_source_unref(retrySource);
}

void Manager::scheduleRetry()
{
    if (retrySource)
        return;
    uint64_t now{};
    if (sd_event_now(eventLoop.get(), CLOCK_MONOTONIC, &now) < 0)
        throw std::runtime_error("cannot read reconciliation clock");
    const auto result = sd_event_add_time(
        eventLoop.get(), &retrySource, CLOCK_MONOTONIC, now + retryInterval, 0,
        [](sd_event_source* source, uint64_t, void* userdata) {
            auto* manager = static_cast<Manager*>(userdata);
            manager->reconcile();
            uint64_t next{};
            if (sd_event_now(manager->eventLoop.get(), CLOCK_MONOTONIC,
                             &next) >= 0)
            {
                sd_event_source_set_time(source, next + retryInterval);
                sd_event_source_set_enabled(source, SD_EVENT_ONESHOT);
            }
            return 0;
        },
        this);
    if (result < 0)
        throw std::runtime_error("cannot schedule dump reconciliation");
}

void Manager::reconcile()
{
    // Scan every pending reservation, even if its watch must wait for a
    // later pass. Directory discovery alone cannot authorize a new dump.
    size_t added = 0;
    for (const auto& [id, entry] : entries)
    {
        if (auto* local = dynamic_cast<openpower::dump::Entry*>(entry.get()))
        {
            auto* loop = added < watchesPerPass ? eventLoop.get() : nullptr;
            if (local->reconcile(loop))
                ++added;
        }
    }
}

sdbusplus::object_path Manager::createDump(
    phosphor::dump::DumpCreateParams params)
{
    try
    {
        if (!allocatorReady || lastEntryId >= DUMP_ID_VALUE_MASK)
            throw std::runtime_error(
                "dump allocator is unavailable or exhausted");
        DumpEntryFactory factory(bus, baseEntryPath, *this);
        auto entry = factory.createEntry(lastEntryId + 1, params);
        auto* local = dynamic_cast<openpower::dump::Entry*>(entry.get());
        if (!local)
            throw std::runtime_error("not a local OpenPOWER entry");
        const auto id = entry->getDumpId();
        const auto directory = dumpRoot / std::format("{:08X}", id);
        // Reserve the counter durably before any object can become visible. A
        // later failure consumes this number rather than reusing its identity.
        // Consume even an uncertain visible allocator replacement. No later
        // request may reuse that identity in this process.
        ++lastEntryId;
        storage::writeHighWater(dumpRoot, lastEntryId);
        if (!std::filesystem::create_directory(directory))
            throw std::runtime_error(
                "dump reservation directory already exists");
        try
        {
            storage::syncDirectory(dumpRoot);
            local->setDirectory(directory);
            local->serialize();
        }
        catch (...)
        {
            // remove() refuses nonempty directories: never erase a payload or
            // visible reservation, including an uncertain replacement.
            std::error_code ignored;
            std::filesystem::remove(directory / phosphor::dump::PRESERVE,
                                    ignored);
            if (std::filesystem::remove(directory, ignored))
            {
                try
                {
                    storage::syncDirectory(dumpRoot);
                }
                catch (const std::exception&)
                {}
            }
            throw;
        }
        const auto [position, inserted] = entries.emplace(id, std::move(entry));
        if (!inserted)
            throw std::runtime_error("dump identifier is already registered");
        local->reconcile(eventLoop.get());
        position->second->publish();
        if (position->second->status() ==
            phosphor::dump::OperationStatus::InProgress)
        {
            // A new collection request is distinct from object discovery.
            // Restoration and entry-only registration never emit this signal.
            try
            {
                auto requested = collectionInterface.new_signal("Requested");
                requested.append(sdbusplus::object_path(
                    baseEntryPath + "/" + std::format("{:08X}", id)));
                requested.signal_send();
            }
            catch (const std::exception& error)
            {
                // The entry is already durable and public. A best-effort
                // notification failure cannot undo its allocated identity.
                lg2::error("Cannot notify collector for {DUMP_ID}: {ERROR}",
                           "DUMP_ID", id, "ERROR", error);
            }
        }
        return baseEntryPath + "/" + std::format("{:08X}", id);
    }
    catch (const sdbusplus::exception::generated_exception&)
    {
        throw;
    }
    catch (const std::exception& error)
    {
        lg2::error("Cannot register dump: {ERROR}", "ERROR", error);
        throw sdbusplus::xyz::openbmc_project::Common::Error::Unavailable{};
    }
}

void Manager::restore()
{
    try
    {
        lastEntryId = storage::readHighWater(dumpRoot);
        allocatorReady = true;
    }
    catch (const std::exception& error)
    {
        // Corrupt allocation metadata cannot authorize identifier reuse.
        lg2::error("Cannot restore dump allocator: {ERROR}", "ERROR", error);
    }
    DumpEntryFactory factory(bus, baseEntryPath, *this);
    for (const auto& item : std::filesystem::directory_iterator(dumpRoot))
    {
        const auto id = storage::parseEntryId(item.path().filename().string());
        if (!id || !std::filesystem::is_directory(item.symlink_status()))
            continue;
        lastEntryId = std::max(lastEntryId, *id & DUMP_ID_VALUE_MASK);
        try
        {
            const auto object = std::filesystem::path(baseEntryPath) /
                                std::format("{:08X}", *id);
            auto entry = factory.createEntryForRestore(*id, object);
            auto* local = dynamic_cast<openpower::dump::Entry*>(entry.get());
            if (!local)
                continue;
            local->deserialize(item.path());
            const auto details = storage::findDumpFile(item.path());
            if (!local->restoredRecord())
            {
                // Legacy entries without pending metadata are restorable only
                // from a valid complete local artifact.
                if (!details)
                    continue;
                local->restoreFile(details->timestamp, details->size,
                                   details->path);
                local->serialize();
            }
            else if (details && local->awaitingFile())
            {
                try
                {
                    local->update(details->timestamp, details->size,
                                  details->path);
                }
                catch (const std::exception& error)
                {
                    // A valid pending reservation remains available while a
                    // transient completion commit is retried by its watch/scan.
                    lg2::error(
                        "Pending dump completion retained for retry: {ERROR}",
                        "ERROR", error);
                }
            }
            const auto [position, inserted] =
                entries.emplace(*id, std::move(entry));
            if (inserted)
            {
                try
                {
                    position->second->publish();
                }
                catch (...)
                {
                    // Never leave a partially published object poisoning
                    // GetManagedObjects for the healthy restored entries.
                    entries.erase(position);
                    throw;
                }
            }
        }
        catch (const std::exception& error)
        {
            lg2::error("Retaining unrestored dump {PATH}: {ERROR}", "PATH",
                       item.path(), "ERROR", error);
        }
    }
    if (allocatorReady)
    {
        // Upgrade old layouts and retain a high-water mark even after deletion.
        try
        {
            storage::writeHighWater(dumpRoot, lastEntryId);
        }
        catch (const std::exception& error)
        {
            allocatorReady = false;
            lg2::error("Cannot commit restored allocator: {ERROR}", "ERROR",
                       error);
        }
    }
    reconcile();
    scheduleRetry();
}
} // namespace openpower::dump
