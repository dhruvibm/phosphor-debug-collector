#include "op_dump_util.hpp"

#include "dump_manager.hpp"
#include "dump_utils.hpp"

#include <unistd.h>

#include <com/ibm/Dump/Create/common.hpp>
#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Common/OriginatedBy/common.hpp>
#include <xyz/openbmc_project/Common/error.hpp>
#include <xyz/openbmc_project/Dump/Create/common.hpp>
#include <xyz/openbmc_project/Dump/Create/error.hpp>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <sstream>

namespace openpower::dump::util
{

namespace
{
template <typename T>
std::optional<T> safeExtractParameter(
    const std::string& key, const phosphor::dump::DumpCreateParams& params)
{
    auto it = params.find(key);
    if (it == params.end())
    {
        return std::nullopt;
    }
    if (!std::holds_alternative<T>(it->second))
    {
        lg2::error("An invalid value was passed for {KEY}", "KEY", key);
        throwInvalidArgument(key, "INVALID_INPUT");
    }
    return std::get<T>(it->second);
}
} // namespace

bool isOPDumpsEnabled(sdbusplus::bus_t& bus)
{
    // Fail open if the policy cannot be read so diagnostic data is not lost.
    auto isEnabled = true;

    constexpr auto enable = "xyz.openbmc_project.Object.Enable";
    constexpr auto policy = "/xyz/openbmc_project/dump/system_dump_policy";
    constexpr auto property = "org.freedesktop.DBus.Properties";

    try
    {
        auto service = phosphor::dump::getService(bus, policy, enable);

        auto method =
            bus.new_method_call(service.c_str(), policy, property, "Get");
        method.append(enable, "Enabled");
        auto reply = bus.call(method);
        auto v = reply.unpack<std::variant<bool>>();

        isEnabled = std::get<bool>(v);
    }
    catch (const sdbusplus::exception::internal_exception& e)
    {
        lg2::error("Error: {ERROR} in getting dump policy, default is enabled",
                   "ERROR", e);
    }
    return isEnabled;
}

BIOSAttrValueType readBIOSAttribute(const std::string& attrName,
                                    sdbusplus::bus_t& bus)
{
    std::tuple<std::string, BIOSAttrValueType, BIOSAttrValueType> attrVal;
    auto method = bus.new_method_call(
        "xyz.openbmc_project.BIOSConfigManager",
        "/xyz/openbmc_project/bios_config/manager",
        "xyz.openbmc_project.BIOSConfig.Manager", "GetAttribute");
    method.append(attrName);
    try
    {
        auto result = bus.call(method);
        result.read(std::get<0>(attrVal), std::get<1>(attrVal),
                    std::get<2>(attrVal));
    }
    catch (const sdbusplus::exception::internal_exception& e)
    {
        lg2::error("Failed to read BIOS Attribute: {ATTRIBUTE_NAME}",
                   "ATTRIBUTE_NAME", attrName);
        throw;
    }
    return std::get<1>(attrVal);
}

bool isSystemDumpInProgress(sdbusplus::bus_t& bus)
{
    try
    {
        auto dumpInProgress = std::get<std::string>(
            readBIOSAttribute("pvm_sys_dump_active", bus));
        if (dumpInProgress == "Enabled")
        {
            lg2::info("A system dump is already in progress");
            return true;
        }
    }
    catch (const std::bad_variant_access& ex)
    {
        lg2::error("Failed to read pvm_sys_dump_active property value due "
                   "to bad variant access error:{ERROR}",
                   "ERROR", ex);
        return false;
    }
    catch (const std::exception& ex)
    {
        lg2::error("Failed to read pvm_sys_dump_active error:{ERROR}", "ERROR",
                   ex);
        return false;
    }

    lg2::info("Another system dump is not in progress");
    return false;
}

openpower::dump::DumpParameters extractDumpParameters(
    const phosphor::dump::DumpCreateParams& params)
{
    using OpCreate = sdbusplus::common::com::ibm::dump::Create;
    using xyzCreate = sdbusplus::common::xyz::openbmc_project::dump::Create;

    // Extract mandatory parameters
    std::optional<std::string> type = safeExtractParameter<std::string>(
        OpCreate::convertCreateParametersToString(
            OpCreate::CreateParameters::DumpType),
        params);

    // Existing system dump callers do not provide DumpType. Keep those
    // requests working while allowing new callers to select other types.
    openpower::dump::OpDumpTypes dumpType = OpDumpTypes::System;
    if (type.has_value())
    {
        dumpType = OpCreate::convertDumpTypeFromString(*type);
    }

    std::string originatorId =
        safeExtractParameter<std::string>(
            xyzCreate::convertCreateParametersToString(
                xyzCreate::CreateParameters::OriginatorId),
            params)
            .value_or("");

    std::optional<std::string> originatorTypeStr =
        safeExtractParameter<std::string>(
            xyzCreate::convertCreateParametersToString(
                xyzCreate::CreateParameters::OriginatorType),
            params);

    phosphor::dump::originatorTypes originatorType =
        phosphor::dump::originatorTypes::Internal;

    if (originatorTypeStr.has_value())
    {
        originatorType = sdbusplus::xyz::openbmc_project::Common::server::
            OriginatedBy::convertOriginatorTypesFromString(*originatorTypeStr);
    }

    // Extract optional parameters
    std::optional<std::string> vspString = safeExtractParameter<std::string>(
        OpCreate::convertCreateParametersToString(
            OpCreate::CreateParameters::VSPString),
        params);

    std::optional<std::string> userChallenge =
        safeExtractParameter<std::string>(
            OpCreate::convertCreateParametersToString(
                OpCreate::CreateParameters::Password),
            params);

    std::optional<std::string> acfPath = safeExtractParameter<std::string>(
        OpCreate::convertCreateParametersToString(
            OpCreate::CreateParameters::ACFPath),
        params);

    std::optional<uint64_t> eid = safeExtractParameter<uint64_t>(
        OpCreate::convertCreateParametersToString(
            OpCreate::CreateParameters::ErrorLogId),
        params);

    std::optional<uint64_t> fid = safeExtractParameter<uint64_t>(
        OpCreate::convertCreateParametersToString(
            OpCreate::CreateParameters::FailingUnitId),
        params);

    std::optional<std::string> dumpFilesPath =
        safeExtractParameter<std::string>(
            OpCreate::convertCreateParametersToString(
                OpCreate::CreateParameters::DumpFilesPath),
            params);

    const auto triggerTypeKey = OpCreate::convertCreateParametersToString(
        OpCreate::CreateParameters::SBEDumpTriggerType);
    auto triggerTypeString =
        safeExtractParameter<std::string>(triggerTypeKey, params);
    std::optional<DumpParameters::SBEDumpTriggerType> sbeDumpTriggerType;
    if (triggerTypeString.has_value())
    {
        sbeDumpTriggerType =
            OpCreate::convertStringToSBEDumpTriggerType(*triggerTypeString);
        if (!sbeDumpTriggerType.has_value())
        {
            lg2::error("An invalid value was passed for {KEY}", "KEY",
                       triggerTypeKey);
            throwInvalidArgument(triggerTypeKey, "INVALID_INPUT");
        }
    }

    if (eid && *eid > std::numeric_limits<uint32_t>::max())
    {
        throwInvalidArgument("ERROR_LOG_ID", "OUT_OF_RANGE");
    }

    // This additive CreateParameters contract is paired with the PDI schema.
    // A literal keeps community-PDI compilation possible without fabricating
    // a generated enum; the accepted values use real Progress enum parsing.
    constexpr auto statusKey =
        "com.ibm.Dump.Create.CreateParameters.OperationStatus";
    auto status = phosphor::dump::OperationStatus::InProgress;
    if (const auto value = safeExtractParameter<std::string>(statusKey, params))
    {
        try
        {
            status = sdbusplus::xyz::openbmc_project::Common::server::Progress::
                convertOperationStatusFromString(*value);
        }
        catch (const std::exception&)
        {
            throwInvalidArgument("OPERATION_STATUS", "INVALID_INPUT");
        }
        if (status != phosphor::dump::OperationStatus::InProgress &&
            status != phosphor::dump::OperationStatus::NotStarted)
        {
            throwInvalidArgument("OPERATION_STATUS", "UNSUPPORTED_STATUS");
        }
        if (status == phosphor::dump::OperationStatus::NotStarted &&
            dumpType != OpDumpTypes::System &&
            dumpType != OpDumpTypes::Resource)
        {
            throwInvalidArgument("OPERATION_STATUS", "UNSUPPORTED_DUMP_TYPE");
        }
    }

    return {dumpType,      vspString,
            userChallenge, acfPath,
            eid,           fid,
            originatorId,  originatorType,
            dumpFilesPath, sbeDumpTriggerType,
            status};
}

[[noreturn]] void throwInvalidArgument(const std::string& argumentName,
                                       const std::string& errorDetail)
{
    using namespace phosphor::logging;
    using InvalidArgument =
        sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument;
    using Argument = xyz::openbmc_project::Common::InvalidArgument;

    elog<InvalidArgument>(Argument::ARGUMENT_NAME(argumentName.c_str()),
                          Argument::ARGUMENT_VALUE(errorDetail.c_str()));
}

uint64_t timeToEpoch(const std::string& timeString)
{
    using namespace std::chrono;

    std::tm t{};
    std::istringstream ss(timeString);
    ss >> std::get_time(&t, "%Y%m%d%H%M%S");
    if (ss.fail())
    {
        lg2::error("Invalid human readable time value {TIMESTRING}",
                   "TIMESTRING", timeString);
        return duration_cast<microseconds>(
                   system_clock::now().time_since_epoch())
            .count();
    }

    const auto epochSeconds = ::timegm(&t);
    if (epochSeconds == -1)
    {
        lg2::error("Failed to convert time value {TIMESTRING}", "TIMESTRING",
                   timeString);
        return duration_cast<microseconds>(
                   system_clock::now().time_since_epoch())
            .count();
    }

    return duration_cast<microseconds>(seconds(epochSeconds)).count();
}

} // namespace openpower::dump::util
