#include "dump_entry.hpp"

#include "dump_actions.hpp"
#include "dump_manager.hpp"
#include "dump_metadata.hpp"

#include <fcntl.h>

#include <nlohmann/json.hpp>
#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdeventplus/event.hpp>
#include <sdeventplus/source/event.hpp>
#include <xyz/openbmc_project/Common/File/error.hpp>
#include <xyz/openbmc_project/Common/error.hpp>

#include <cstring>

namespace phosphor
{
namespace dump
{

using namespace phosphor::logging;

void Entry::delete_()
{
    ActionReporter::report(DumpAction::Delete, objectPath, id, file);
    // Remove Dump entry D-bus object
    parent.erase(id);
}

bool Entry::offloaded(bool value)
{
    const bool wasOffloaded = EntryIfaces::offloaded();
    if (published && (value != wasOffloaded || offloadNeedsConfirmation))
    {
        EntryIfaces::offloaded(value, true);
        const auto result = persistState(status());
        EntryIfaces::offloaded(wasOffloaded, true);
        if (result == PersistenceResult::notCommitted)
            throwPropertyUnavailable("Cannot commit dump offload metadata");
        if (result == PersistenceResult::durabilityUnknown)
        {
            // The replacement is visible. Expose its value, report uncertainty
            // and require an idempotent retry before acknowledging the action.
            EntryIfaces::offloaded(value);
            offloadNeedsConfirmation = true;
            offloadActionPending = offloadActionPending ||
                                   (value && !wasOffloaded);
            throwPropertyUnavailable(
                "Offload metadata replaced; durability unconfirmed, retry");
        }
    }
    const bool result = EntryIfaces::offloaded(value, !published);
    if (published && value && (!wasOffloaded || offloadActionPending))
        ActionReporter::report(DumpAction::Offload, objectPath, id, file);
    offloadNeedsConfirmation = false;
    offloadActionPending = false;
    return result;
}

void Entry::throwPropertyUnavailable(const char* reason)
{
    // Property callbacks marshal internal SdBusError even when an older
    // generated interface does not yet declare this property error.
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_error_set(&error, "xyz.openbmc_project.Common.Error.Unavailable",
                     reason);
    throw sdbusplus::exception::SdBusError(&error, "Dump property update");
}

sdbusplus::message::unix_fd Entry::getFileHandle()
{
    using namespace sdbusplus::xyz::openbmc_project::Common::File::Error;
    using metadata = xyz::openbmc_project::Common::File::Open;
    if (file.empty())
    {
        lg2::error("Failed to get file handle: File path is empty.");
        elog<sdbusplus::xyz::openbmc_project::Common::Error::Unavailable>();
    }

    if (fdCloseEventSource)
    {
        // Return the existing file descriptor
        return fdCloseEventSource->first;
    }

    int fd = open(file.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd == -1)
    {
        auto err = errno;
        lg2::error("Failed to open dump file: id: {ID} error: {ERRNO}", "ID",
                   id, "ERRNO", std::strerror(errno));
        elog<Open>(metadata::ERRNO(err), metadata::PATH(file.c_str()));
    }

    // Create a new Defer event source for closing this fd
    sdeventplus::Event event = sdeventplus::Event::get_default();
    auto eventSource = std::make_unique<sdeventplus::source::Defer>(
        event, [this](auto& /*source*/) { closeFD(); });

    // Store the file descriptor and event source in the optional pair
    fdCloseEventSource = std::make_pair(fd, std::move(eventSource));

    return fd;
}

void Entry::serialize()
{
    persistState(status());
}

PersistenceResult Entry::persistState(OperationStatus persistedStatus)
{
    if (file.empty() || !restoredMetadataSafe)
    {
        return lastPersistenceResult = PersistenceResult::notCommitted;
    }
    // Folder for serialized entry
    std::filesystem::path dir = file.parent_path() / PRESERVE;

    // Serialized entry file
    std::filesystem::path serializePath = dir / SERIAL_FILE;
    try
    {
        nlohmann::json j;
        j["version"] = CLASS_SERIALIZATION_VERSION;
        j["dumpId"] = id;
        j["originatorId"] = originatorId();
        j["originatorType"] = originatorType();
        j["startTime"] = startTime();
        j["status"] = persistedStatus;
        j["size"] = size();
        j["elapsed"] = elapsed();
        j["completedTime"] = completedTime();
        j["offloaded"] = offloaded();
        writeJsonAtomically(serializePath, j);
        return lastPersistenceResult = PersistenceResult::durable;
    }
    catch (const MetadataDurabilityError& error)
    {
        lg2::error("Metadata replacement needs synchronization: {PATH} {ERROR}",
                   "PATH", serializePath, "ERROR", error);
        return lastPersistenceResult = PersistenceResult::durabilityUnknown;
    }
    catch (const std::exception& e)
    {
        lg2::error("Serialization error: {PATH} {ERROR} ", "PATH",
                   serializePath, "ERROR", e);

        return lastPersistenceResult = PersistenceResult::notCommitted;
    }
}

void Entry::deserialize(const std::filesystem::path& dumpPath)
{
    const auto path = dumpPath / PRESERVE / SERIAL_FILE;
    restoredMetadataSafe = false;
    try
    {
        if (!std::filesystem::exists(std::filesystem::symlink_status(path)))
        {
            // A genuine file-only legacy artifact may acquire metadata.
            restoredMetadataSafe = true;
            return;
        }
        if (std::filesystem::is_symlink(
                std::filesystem::symlink_status(path.parent_path())) ||
            !std::filesystem::is_regular_file(
                std::filesystem::symlink_status(path)))
            throw std::runtime_error("metadata is not a regular local record");
        std::ifstream stream(path);
        const auto value = nlohmann::json::parse(stream);
        auto unsignedField =
            [&](const char* key, uint64_t maximum = UINT64_MAX) {
                const auto& field = value.at(key);
                if (!field.is_number_integer() ||
                    (!field.is_number_unsigned() && field.get<int64_t>() < 0))
                    throw std::runtime_error("invalid unsigned metadata field");
                const auto result = field.get<uint64_t>();
                if (result > maximum)
                    throw std::runtime_error("metadata field out of range");
                return result;
            };
        if (unsignedField("version", UINT32_MAX) !=
                CLASS_SERIALIZATION_VERSION ||
            unsignedField("dumpId", UINT32_MAX) != id)
            throw std::runtime_error(
                "unsupported metadata version or identity");
        const auto originator = value.at("originatorId").get<std::string>();
        const auto& originValue = value.at("originatorType");
        const auto origin =
            originValue.is_string()
                ? EntryIfaces::convertOriginatorTypesFromString(
                      originValue.get<std::string>())
                : static_cast<originatorTypes>(
                      unsignedField("originatorType", UINT32_MAX));
        EntryIfaces::convertOriginatorTypesToString(origin);
        const auto requestTime = unsignedField("startTime");
        const auto acknowledged = value.value("offloaded", false);
        for (const auto* field : {"size", "elapsed", "completedTime"})
            if (value.contains(field))
                unsignedField(field);
        if (value.contains("status"))
        {
            const auto state =
                value.at("status").is_string()
                    ? EntryIfaces::convertOperationStatusFromString(
                          value.at("status").get<std::string>())
                    : static_cast<OperationStatus>(
                          unsignedField("status", UINT32_MAX));
            EntryIfaces::convertOperationStatusToString(state);
        }
        // Decode/validate every retained property before changing any value.
        originatorId(originator, true);
        originatorType(origin, true);
        startTime(requestTime, true);
        EntryIfaces::offloaded(acknowledged, true);
        restoredMetadataSafe = true;
    }
    catch (const std::exception& error)
    {
        lg2::error("Retaining invalid dump metadata {PATH}: {ERROR}", "PATH",
                   path, "ERROR", error);
    }
}

} // namespace dump
} // namespace phosphor
