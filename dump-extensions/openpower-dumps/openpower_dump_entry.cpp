#include "openpower_dump_entry.hpp"

#include "dump_manager.hpp"
#include "dump_offload.hpp"
#include "entry_storage.hpp"

#include <fcntl.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <phosphor-logging/elog.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Common/error.hpp>

#include <format>
#include <stdexcept>

namespace openpower::dump
{
namespace
{
using phosphor::dump::MetadataDurabilityError;
using phosphor::dump::PersistenceResult;
using Progress = sdbusplus::xyz::openbmc_project::Common::server::Progress;
using Originated =
    sdbusplus::xyz::openbmc_project::Common::server::OriginatedBy;

nlohmann::json encodeMetadata(const EntryMetadata& metadata)
{
    nlohmann::json value = nlohmann::json::object();
    if (metadata.systemImpact)
        value["systemImpact"] = *metadata.systemImpact;
    if (metadata.userChallenge)
        value["userChallenge"] = *metadata.userChallenge;
    if (metadata.vspString)
        value["vspString"] = *metadata.vspString;
    if (metadata.errorLogId)
        value["errorLogId"] = *metadata.errorLogId;
    if (metadata.failingUnitId)
        value["failingUnitId"] = *metadata.failingUnitId;
    if (metadata.acfPath)
        value["acfPath"] = *metadata.acfPath;
    if (metadata.dumpFilesPath)
        value["dumpFilesPath"] = *metadata.dumpFilesPath;
    if (metadata.sbeTrigger)
        value["sbeTrigger"] = *metadata.sbeTrigger;
    return value;
}

EntryMetadata decodeMetadata(const nlohmann::json& value)
{
    if (!value.is_object())
        throw std::runtime_error("dump metadata is not an object");
    EntryMetadata metadata;
    if (value.contains("systemImpact"))
    {
        const auto impact = static_cast<uint32_t>(
            storage::unsignedValue(value, "systemImpact", UINT32_MAX));
        // Validate the generated enum before any property setter can retain
        // an invalid value that would break later ObjectManager replies.
        system::SystemIntf::convertSystemImpactToString(
            static_cast<system::SystemImpact>(impact));
        metadata.systemImpact = impact;
    }
    if (value.contains("userChallenge"))
        metadata.userChallenge = value.at("userChallenge").get<std::string>();
    if (value.contains("vspString"))
        metadata.vspString = value.at("vspString").get<std::string>();
    if (value.contains("errorLogId"))
        metadata.errorLogId =
            storage::unsignedValue(value, "errorLogId", UINT32_MAX);
    if (value.contains("failingUnitId"))
        metadata.failingUnitId =
            storage::unsignedValue(value, "failingUnitId", UINT32_MAX);
    if (value.contains("acfPath"))
        metadata.acfPath = value.at("acfPath").get<std::string>();
    if (value.contains("dumpFilesPath"))
        metadata.dumpFilesPath = value.at("dumpFilesPath").get<std::string>();
    if (value.contains("sbeTrigger"))
    {
        metadata.sbeTrigger = value.at("sbeTrigger").get<std::string>();
        sdbusplus::common::com::ibm::dump::Create::
            convertSBEDumpTriggerTypeFromString(*metadata.sbeTrigger);
    }
    return metadata;
}
struct LegacyCommon
{
    std::string originator;
    originatorTypes originatorType;
    uint64_t startTime;
    bool offloaded;
};

std::optional<LegacyCommon> readLegacyCommon(
    const std::filesystem::path& directory, uint32_t id)
{
    const auto path =
        directory / phosphor::dump::PRESERVE / phosphor::dump::SERIAL_FILE;
    if (!std::filesystem::exists(std::filesystem::symlink_status(path)))
        return std::nullopt;
    const auto value = storage::readJson(path);
    if (storage::unsignedValue(value, "version", UINT32_MAX) !=
            phosphor::dump::CLASS_SERIALIZATION_VERSION ||
        storage::unsignedValue(value, "dumpId", UINT32_MAX) != id)
        throw std::runtime_error(
            "invalid legacy common dump metadata identity");
    const auto& storedOriginator = value.at("originatorType");
    const auto originatorType =
        storedOriginator.is_string()
            ? Originated::convertOriginatorTypesFromString(
                  storedOriginator.get<std::string>())
            : static_cast<originatorTypes>(
                  storage::unsignedValue(value, "originatorType", UINT32_MAX));
    Originated::convertOriginatorTypesToString(originatorType);
    return LegacyCommon{value.at("originatorId").get<std::string>(),
                        originatorType,
                        storage::unsignedValue(value, "startTime"),
                        value.value("offloaded", false)};
}
} // namespace

phosphor::dump::OperationStatus Entry::status(OperationStatus value)
{
    if (!published)
        return phosphor::dump::EntryIfaces::status(value, true);
    if (value == status() && !stateNeedsConfirmation)
        return value;
    if (value == OperationStatus::Completed ||
        status() == OperationStatus::Completed)
        throwPropertyUnavailable(
            "Readiness is established by the local artifact");
    const auto result = persistState(value);
    if (result == PersistenceResult::notCommitted)
        throwPropertyUnavailable("The local dump state could not be committed");
    const auto updated = phosphor::dump::EntryIfaces::status(value);
    stateNeedsConfirmation = result == PersistenceResult::durabilityUnknown;
    updateWatch(entryBus.get_event());
    if (stateNeedsConfirmation)
        throwPropertyUnavailable(
            "Dump state replaced; durability unconfirmed, retry");
    return updated;
}

bool Entry::awaitingFile() const
{
    return status() == OperationStatus::NotStarted ||
           status() == OperationStatus::InProgress;
}

void Entry::updateWatch(sd_event* event)
{
    if (!awaitingFile())
    {
        fileWatch.reset();
        return;
    }
    if (fileWatch || !event)
        return;

    // sd-event shares the inotify instance across pending reservations.
    // The source belongs to this entry and is released on deletion as well.
    sd_event_source* source = nullptr;
    const auto result = sd_event_add_inotify(
        event, &source, directory.c_str(),
        IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF |
            IN_ONLYDIR | IN_DONT_FOLLOW,
        [](sd_event_source* source, const inotify_event* change, void* data) {
            auto& entry = *static_cast<Entry*>(data);
            if (change->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED))
            {
                auto* loop = sd_event_source_get_event(source);
                entry.fileWatch.reset();
                entry.reconcile(loop);
            }
            else if (change->mask & IN_Q_OVERFLOW)
                entry.checkPublication();
            else if (change->len && !(change->mask & IN_ISDIR))
                entry.checkPublication(change->name);
            return 0;
        },
        this);
    if (result < 0)
    {
        // A watch failure must not block scanning or fail a durable request.
        lg2::error("Cannot watch dump directory {PATH}: {ERROR}", "PATH",
                   directory, "ERROR", -result);
        return;
    }
    fileWatch.reset(source);
}

void Entry::checkPublication(const char* name)
{
    try
    {
        const auto details = storage::findDumpFile(directory);
        if (details && details->id == id &&
            (!name || details->path.filename() == name))
            update(details->timestamp, details->size, details->path);
    }
    catch (const std::exception& error)
    {
        lg2::error("Pending dump retained for retry: {PATH}: {ERROR}", "PATH",
                   directory, "ERROR", error);
    }
}

bool Entry::reconcile(sd_event* event)
{
    if (!awaitingFile())
        return false;
    std::error_code error;
    if (!std::filesystem::is_directory(
            std::filesystem::symlink_status(directory, error)))
        return false;
    // Arm before scanning so a file arriving during recovery is not missed.
    const bool watching = bool(fileWatch);
    updateWatch(event);
    checkPublication();
    return !watching && fileWatch;
}

void Entry::delete_()
{
    try
    {
        if (directory.empty())
            throw std::runtime_error("dump has no reservation directory");
        auto checkWritable = [](const std::filesystem::path& path) {
            if (::faccessat(AT_FDCWD, path.c_str(), W_OK | X_OK, AT_EACCESS) !=
                0)
                throw std::system_error(errno, std::generic_category(),
                                        "remove dump directory");
        };
        checkWritable(directory.parent_path());
        checkWritable(directory);
        // Reject ordinary permission failures before removing any payload or
        // reservation metadata. Later filesystem errors still preserve the
        // live entry and are reported as failures, never successful actions.
        for (const auto& item :
             std::filesystem::recursive_directory_iterator(directory))
            if (std::filesystem::is_directory(item.symlink_status()))
                checkWritable(item.path());
        std::filesystem::remove_all(directory);
        storage::syncDirectory(directory.parent_path());
    }
    catch (const std::exception& error)
    {
        lg2::error("Cannot delete local dump {DUMP_ID}: {ERROR}", "DUMP_ID", id,
                   "ERROR", error);
        throw sdbusplus::xyz::openbmc_project::Common::Error::InternalFailure{};
    }
    phosphor::dump::Entry::delete_();
}

void Entry::initiateOffload(std::string uri)
{
    const auto previousUri = offloadUri();
    try
    {
        if (status() != OperationStatus::Completed || file.empty())
            throw sdbusplus::xyz::openbmc_project::Common::Error::Unavailable{};
        phosphor::dump::offload::requestOffload(file, id, uri);
        // The common acknowledged-Offloaded setter calls our persistState
        // before publication. Include the URI in that same prospective record.
        phosphor::dump::EntryIfaces::offloadUri(uri, true);
        // URI and acknowledgement are one prospective transaction, even for
        // a repeated offload. Two independent writes could commit URI2 and
        // then incorrectly restore URI1 after a later pre-write failure.
        if (uri != previousUri)
            offloadNeedsConfirmation = true;
        offloaded(true);
        phosphor::dump::EntryIfaces::offloadUri(previousUri, true);
        phosphor::dump::EntryIfaces::offloadUri(std::move(uri));
    }
    catch (const sdbusplus::exception::generated_exception&)
    {
        if (lastPersistenceResult != PersistenceResult::durabilityUnknown)
            phosphor::dump::EntryIfaces::offloadUri(previousUri, true);
        throw;
    }
    catch (const std::exception& error)
    {
        if (lastPersistenceResult != PersistenceResult::durabilityUnknown)
            phosphor::dump::EntryIfaces::offloadUri(previousUri, true);
        lg2::error("Cannot offload local dump {DUMP_ID}: {ERROR}", "DUMP_ID",
                   id, "ERROR", error);
        throw sdbusplus::xyz::openbmc_project::Common::Error::Unavailable{};
    }
}

nlohmann::json Entry::snapshot(OperationStatus state,
                               const std::filesystem::path& path,
                               uint64_t fileSize, uint64_t completion) const
{
    return {{"version", 2},
            {"dumpId", id},
            {"status", Progress::convertOperationStatusToString(state)},
            {"startTime", startTime()},
            {"completedTime", completion},
            {"originatorId", originatorId()},
            {"originatorType",
             Originated::convertOriginatorTypesToString(originatorType())},
            {"pelid", pelid()},
            {"fileName", path.filename().string()},
            {"size", fileSize},
            {"offloaded", offloaded()},
            {"offloadUri", offloadUri()},
            {"metadata", encodeMetadata(getMetadata())}};
}

void Entry::serialize()
{
    if (directory.empty())
        throw std::runtime_error("dump has no reservation directory");
    const auto result = persistState(status());
    if (result == PersistenceResult::durabilityUnknown)
        throw MetadataDurabilityError(
            std::make_error_code(std::errc::io_error));
    if (result != PersistenceResult::durable)
        throw std::runtime_error("cannot commit dump reservation");
}

phosphor::dump::PersistenceResult Entry::persistState(
    OperationStatus persistedStatus)
{
    try
    {
        storage::writeJson(
            directory / phosphor::dump::PRESERVE / OP_SERIAL_FILE,
            snapshot(persistedStatus, file, size(), completedTime()));
        return lastPersistenceResult = PersistenceResult::durable;
    }
    catch (const MetadataDurabilityError& error)
    {
        lg2::error("Dump record replaced; durability unconfirmed: {ERROR}",
                   "ERROR", error);
        return lastPersistenceResult = PersistenceResult::durabilityUnknown;
    }
    catch (const std::exception& error)
    {
        lg2::error("Cannot persist dump state: {ERROR}", "ERROR", error);
        return lastPersistenceResult = PersistenceResult::notCommitted;
    }
}

void Entry::applyFile(uint64_t timeStamp, uint64_t fileSize,
                      const std::filesystem::path& filePath)
{
    file = filePath;
    size(fileSize, !published);
    elapsed(timeStamp, !published);
    completedTime(timeStamp, !published);
    prepareCompletion();
    // Readiness is the final externally visible transition.
    phosphor::dump::EntryIfaces::status(OperationStatus::Completed, !published);
    fileWatch.reset();
}

void Entry::update(uint64_t timeStamp, uint64_t fileSize,
                   const std::filesystem::path& filePath)
{
    if (status() == OperationStatus::Completed)
    {
        if (file != filePath || size() != fileSize ||
            completedTime() != timeStamp)
            throw std::runtime_error(
                "completed entry already owns a different artifact");
        return;
    }
    if (filePath.parent_path() != directory)
        throw std::runtime_error("dump file is outside its reservation");
    // The durable record, including a valid final artifact, precedes all
    // Completed observers. A failed write leaves the prior live state intact.
    storage::syncFile(filePath, fileSize);
    storage::syncDirectory(directory);
    storage::writeJson(
        directory / phosphor::dump::PRESERVE / OP_SERIAL_FILE,
        snapshot(OperationStatus::Completed, filePath, fileSize, timeStamp));
    applyFile(timeStamp, fileSize, filePath);
}

void Entry::restoreFile(uint64_t timeStamp, uint64_t fileSize,
                        const std::filesystem::path& filePath)
{
    if (startTime() == 0)
        startTime(timeStamp, true);
    applyFile(timeStamp, fileSize, filePath);
}

void Entry::deserialize(const std::filesystem::path& dumpPath)
{
    directory = dumpPath;
    auto applyCommon = [this](const std::optional<LegacyCommon>& common) {
        if (common)
        {
            originatorId(common->originator, true);
            originatorType(common->originatorType, true);
            startTime(common->startTime, true);
            offloaded(common->offloaded, true);
        }
    };
    const auto path = directory / phosphor::dump::PRESERVE / OP_SERIAL_FILE;
    if (!std::filesystem::exists(std::filesystem::symlink_status(path)))
    {
        applyCommon(readLegacyCommon(dumpPath, id));
        return;
    }
    const auto value = storage::readJson(path);
    storage::syncFile(path, std::filesystem::file_size(path));
    storage::syncDirectory(path.parent_path());
    storage::syncDirectory(directory);
    if (storage::unsignedValue(value, "dumpId", UINT32_MAX) != id)
        throw std::runtime_error("dump metadata identifier mismatch");
    const auto version = storage::unsignedValue(value, "version", UINT32_MAX);
    if (version == OP_SERIALIZATION_VERSION)
    {
        const auto metadata = decodeMetadata(value);
        const auto association = static_cast<uint32_t>(
            value.contains("pelid")
                ? storage::unsignedValue(value, "pelid", UINT32_MAX)
                : metadata.errorLogId.value_or(0));
        const auto common = readLegacyCommon(dumpPath, id);
        applyCommon(common);
        restoreMetadata(metadata);
        pelid(association, true);
        return;
    }
    if (version != 2)
        throw std::runtime_error("unsupported dump metadata version");
    const auto state = Progress::convertOperationStatusFromString(
        value.at("status").get<std::string>());
    const auto requestTime = storage::unsignedValue(value, "startTime");
    if (requestTime == 0)
        throw std::runtime_error("missing original request timestamp");
    const auto name = value.at("fileName").get<std::string>();
    if (!name.empty() && std::filesystem::path(name).filename() != name)
        throw std::runtime_error("invalid persisted dump filename");
    std::optional<storage::DumpFile> details;
    if (state == OperationStatus::Completed)
    {
        details = storage::parseDumpFile(directory / name);
        if (!details || details->id != id ||
            details->size != storage::unsignedValue(value, "size") ||
            details->timestamp !=
                storage::unsignedValue(value, "completedTime"))
            throw std::runtime_error(
                "committed dump artifact does not match metadata");
    }
    else if (!name.empty() || storage::unsignedValue(value, "size") != 0)
        throw std::runtime_error(
            "pending record contains a completed artifact");

    // Decode every scalar and enum before mutating any generated property.
    const auto originator = value.at("originatorId").get<std::string>();
    const auto origin = Originated::convertOriginatorTypesFromString(
        value.at("originatorType").get<std::string>());
    const auto association = static_cast<uint32_t>(
        storage::unsignedValue(value, "pelid", UINT32_MAX));
    const auto metadata = decodeMetadata(value.at("metadata"));
    const auto uri = value.value("offloadUri", std::string{});
    const auto acknowledged = value.value("offloaded", false);
    originatorId(originator, true);
    originatorType(origin, true);
    startTime(requestTime, true);
    pelid(association, true);
    restoreMetadata(metadata);
    offloadUri(uri, true);
    offloaded(acknowledged, true);
    if (details)
        applyFile(details->timestamp, details->size, details->path);
    else
        phosphor::dump::EntryIfaces::status(state, true);
    recordRestored = true;
}
} // namespace openpower::dump
