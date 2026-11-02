#include "dump_entry_factory.hpp"

#include "op_dump_consts.hpp"
#include "op_dump_util.hpp"
#include "openpower_dump_entry.hpp"

#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Common/error.hpp>
#include <xyz/openbmc_project/Dump/Create/error.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <string_view>

namespace openpower::dump
{

using namespace phosphor::logging;
using namespace sdbusplus::xyz::openbmc_project::Common::Error;

namespace
{
bool createsNonDisruptiveSystemDump(const std::optional<std::string>& vspString)
{
    if (!vspString.has_value() || vspString->empty())
    {
        return true;
    }

    constexpr std::string_view systemSelector = "SYSTEM";
    return vspString->size() == systemSelector.size() &&
           std::equal(vspString->begin(), vspString->end(),
                      systemSelector.begin(), [](char input, char expected) {
                          return std::toupper(static_cast<unsigned char>(
                                     input)) == expected;
                      });
}

uint32_t getDumpIdPrefix(OpDumpTypes dumpType)
{
    switch (dumpType)
    {
        case OpDumpTypes::Hardware:
            return HARDWARE_DUMP_ID_PREFIX;
        case OpDumpTypes::Hostboot:
            return HOSTBOOT_DUMP_ID_PREFIX;
        case OpDumpTypes::SBE:
            return SBE_DUMP_ID_PREFIX;
        case OpDumpTypes::MemoryBufferSBE:
            return MSBE_DUMP_ID_PREFIX;
        case OpDumpTypes::System:
            return SYSTEM_DUMP_ID_PREFIX;
        case OpDumpTypes::Resource:
            return RESOURCE_DUMP_ID_PREFIX;
        default:
            lg2::error("Unsupported dump type: {TYPE}", "TYPE", dumpType);
            util::throwInvalidArgument("DUMP_TYPE_NOT_VALID", "INVALID_INPUT");
    }
}

std::optional<OpDumpTypes> getDumpTypeFromId(uint32_t id)
{
    switch (id & DUMP_ID_TYPE_MASK)
    {
        case HARDWARE_DUMP_ID_PREFIX:
            return OpDumpTypes::Hardware;
        case HOSTBOOT_DUMP_ID_PREFIX:
            return OpDumpTypes::Hostboot;
        case SBE_DUMP_ID_PREFIX:
            return OpDumpTypes::SBE;
        case MSBE_DUMP_ID_PREFIX:
            return OpDumpTypes::MemoryBufferSBE;
        case SYSTEM_DUMP_ID_PREFIX:
            return OpDumpTypes::System;
        case RESOURCE_DUMP_ID_PREFIX:
            return OpDumpTypes::Resource;
        default:
            return std::nullopt;
    }
}
} // namespace

std::unique_ptr<phosphor::dump::Entry> DumpEntryFactory::createSystemDumpEntry(
    uint32_t id, const std::filesystem::path& objPath, uint64_t timeStamp,
    const DumpParameters& dumpParams)
{
    if (dumpParams.status != phosphor::dump::OperationStatus::NotStarted)
    {
        using Unavailable =
            sdbusplus::xyz::openbmc_project::Common::Error::Unavailable;

        if (openpower::dump::util::isSystemDumpInProgress(bus))
        {
            lg2::error("Another dump in progress or available to offload");
            elog<Unavailable>();
        }

        using NotAllowed =
            sdbusplus::xyz::openbmc_project::Common::Error::NotAllowed;
        using Reason = xyz::openbmc_project::Common::NotAllowed::REASON;

        auto isHostRunning = false;
        phosphor::dump::HostState hostState;
        try
        {
            isHostRunning = phosphor::dump::isHostRunning();
            hostState = phosphor::dump::getHostState();
        }
        catch (const std::exception& e)
        {
            lg2::error(
                "System state cannot be determined, system dump is not allowed: "
                "{ERROR}",
                "ERROR", e);
            elog<NotAllowed>(Reason("System dump not allowed currently."));
        }
        bool isHostQuiesced = hostState == phosphor::dump::HostState::Quiesced;
        bool isHostTransitioningToOff =
            hostState == phosphor::dump::HostState::TransitioningToOff;
        // Allow creating system dump only when the host is up or quiesced
        // starting to power off
        if (!isHostRunning && !isHostQuiesced && !isHostTransitioningToOff)
        {
            lg2::error("System dump can be initiated only when the host is up "
                       "or quiesced or starting to poweroff");
            elog<NotAllowed>(Reason(
                "System dump can be initiated only when the host is up "
                "or quiesced or starting to poweroff"));
        }
    }

    return std::make_unique<system::Entry>(
        bus, objPath.c_str(), id, timeStamp, 0,
        dumpParams.status, dumpParams.originatorId,
        dumpParams.originatorType, mgr,
        static_cast<uint32_t>(dumpParams.eid.value_or(0)));
}

std::unique_ptr<phosphor::dump::Entry>
    DumpEntryFactory::createResourceDumpEntry(
        uint32_t id, const std::filesystem::path& objPath, uint64_t timeStamp,
        const DumpParameters& dumpParams)
{
    using NotAllowed =
        sdbusplus::xyz::openbmc_project::Common::Error::NotAllowed;
    using Reason = xyz::openbmc_project::Common::NotAllowed::REASON;

    if (dumpParams.status != phosphor::dump::OperationStatus::NotStarted &&
        !phosphor::dump::isHostRunning())
    {
        elog<NotAllowed>(
            Reason("Resource dump can be initiated only when the host is up"));
    }

    if (dumpParams.status != phosphor::dump::OperationStatus::NotStarted &&
        createsNonDisruptiveSystemDump(dumpParams.vspString))
    {
        return std::make_unique<system::Entry>(
            bus, objPath.c_str(), id, timeStamp, 0,
            dumpParams.status,
            dumpParams.originatorId, dumpParams.originatorType,
            system::SystemImpact::NonDisruptive,
            dumpParams.userChallenge.value_or(""), mgr,
            static_cast<uint32_t>(dumpParams.eid.value_or(0)));
    }

    return std::make_unique<resource::Entry>(
        bus, objPath.c_str(), id, timeStamp, 0,
        dumpParams.vspString.value_or(""),
        dumpParams.userChallenge.value_or(""), dumpParams.acfPath.value_or(""),
        dumpParams.status, dumpParams.originatorId,
        dumpParams.originatorType, mgr,
        static_cast<uint32_t>(dumpParams.eid.value_or(0)));
}

std::unique_ptr<phosphor::dump::Entry>
    DumpEntryFactory::createHostbootDumpEntry(
        uint32_t id, const std::filesystem::path& objPath, uint64_t timeStamp,
        const DumpParameters& dumpParams)
{
    if (!dumpParams.eid.has_value())
    {
        lg2::error("Required parameter error log id is missing");
        util::throwInvalidArgument("ERROR_LOG_ID", "ARGUMENT_MISSING");
    }

    return std::make_unique<hostboot::Entry>(
        bus, objPath.c_str(), id, timeStamp, 0, std::filesystem::path(),
        phosphor::dump::OperationStatus::InProgress, dumpParams.originatorId,
        dumpParams.originatorType, dumpParams.eid.value(), mgr);
}

std::unique_ptr<phosphor::dump::Entry>
    DumpEntryFactory::createHardwareDumpEntry(
        uint32_t id, const std::filesystem::path& objPath, uint64_t timeStamp,
        const DumpParameters& dumpParams)
{
    if (!dumpParams.eid.has_value())
    {
        lg2::error("Required parameter error log id is missing");
        util::throwInvalidArgument("ERROR_LOG_ID", "ARGUMENT_MISSING");
    }
    if (!dumpParams.fid.has_value())
    {
        lg2::error("Required parameter id of failing unit is missing");
        util::throwInvalidArgument("FAILING_UNIT_ID", "ARGUMENT_MISSING");
    }

    return std::make_unique<hardware::Entry>(
        bus, objPath.c_str(), id, timeStamp, 0, std::filesystem::path(),
        phosphor::dump::OperationStatus::InProgress, dumpParams.originatorId,
        dumpParams.originatorType, dumpParams.eid.value(),
        dumpParams.fid.value(), mgr);
}

std::unique_ptr<phosphor::dump::Entry> DumpEntryFactory::createSBEDumpEntry(
    uint32_t id, const std::filesystem::path& objPath, uint64_t timeStamp,
    const DumpParameters& dumpParams)
{
    if (!dumpParams.eid.has_value())
    {
        lg2::error("Required parameter error log id is missing");
        util::throwInvalidArgument("ERROR_LOG_ID", "ARGUMENT_MISSING");
    }
    if (!dumpParams.fid.has_value())
    {
        lg2::error("Required parameter id of failing unit is missing");
        util::throwInvalidArgument("FAILING_UNIT_ID", "ARGUMENT_MISSING");
    }
    return std::make_unique<sbe::Entry>(
        bus, objPath.c_str(), id, timeStamp, 0, std::filesystem::path(),
        phosphor::dump::OperationStatus::InProgress, dumpParams.originatorId,
        dumpParams.originatorType, dumpParams.eid.value(),
        dumpParams.fid.value(), mgr, dumpParams.dumpFilesPath,
        dumpParams.sbeDumpTriggerType);
}

std::unique_ptr<phosphor::dump::Entry> DumpEntryFactory::createEntry(
    uint32_t id, const phosphor::dump::DumpCreateParams& params)
{
    DumpParameters dumpParams = util::extractDumpParameters(params);

    using Disabled =
        sdbusplus::xyz::openbmc_project::Dump::Create::Error::Disabled;
    if (isDumpPolicyApplicable(dumpParams.type) && !util::isOPDumpsEnabled(bus))
    {
        lg2::info("OpenPOWER dump is disabled by policy: {TYPE}", "TYPE",
                  dumpParams.type);
        elog<Disabled>();
    }

    auto entryType = dumpParams.type;
    if (dumpParams.type == OpDumpTypes::Resource &&
        dumpParams.status != phosphor::dump::OperationStatus::NotStarted &&
        createsNonDisruptiveSystemDump(dumpParams.vspString))
    {
        entryType = OpDumpTypes::System;
    }

    id |= getDumpIdPrefix(entryType);
    std::string idStr = std::format("{:08X}", id);
    auto objPath = std::filesystem::path(baseEntryPath) / idStr;

    uint64_t timeStamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();

    switch (dumpParams.type)
    {
        case OpDumpTypes::System:
            return createSystemDumpEntry(id, objPath, timeStamp, dumpParams);
        case OpDumpTypes::Resource:
            return createResourceDumpEntry(id, objPath, timeStamp, dumpParams);
        case OpDumpTypes::Hostboot:
            return createHostbootDumpEntry(id, objPath, timeStamp, dumpParams);
        case OpDumpTypes::Hardware:
            return createHardwareDumpEntry(id, objPath, timeStamp, dumpParams);
        case OpDumpTypes::MemoryBufferSBE:
        case OpDumpTypes::SBE:
            return createSBEDumpEntry(id, objPath, timeStamp, dumpParams);
        default:
            util::throwInvalidArgument("DUMP_TYPE_NOT_VALID", "INVALID_INPUT");
    }
}

std::unique_ptr<phosphor::dump::Entry> DumpEntryFactory::createEntryForRestore(
    uint32_t id, const std::filesystem::path& objPath)
{
    auto type = getDumpTypeFromId(id);
    if (!type.has_value())
    {
        lg2::error("Cannot restore unsupported dump ID {DUMP_ID}", "DUMP_ID",
                   std::format("{:08X}", id));
        return nullptr;
    }

    switch (type.value())
    {
        case OpDumpTypes::System:
            return std::make_unique<system::Entry>(bus, objPath.string(), id,
                                                   mgr);
        case OpDumpTypes::Resource:
            return std::make_unique<resource::Entry>(bus, objPath.string(), id,
                                                     mgr);
        case OpDumpTypes::Hostboot:
            return std::make_unique<hostboot::Entry>(bus, objPath.string(), id,
                                                     mgr);
        case OpDumpTypes::Hardware:
            return std::make_unique<hardware::Entry>(bus, objPath.string(), id,
                                                     mgr);
        case OpDumpTypes::MemoryBufferSBE:
        case OpDumpTypes::SBE:
            return std::make_unique<sbe::Entry>(bus, objPath.string(), id, mgr);
        default:
            return nullptr;
    }
}

} // namespace openpower::dump
