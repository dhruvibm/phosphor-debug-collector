#include "op_dump_admission.hpp"

#include <com/ibm/Dump/Create/common.hpp>
#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Common/error.hpp>
#include <xyz/openbmc_project/Dump/Create/error.hpp>

#include <string_view>

namespace openpower::dump::util
{

void validateAdmission(sdbusplus::bus_t& bus, OpDumpTypes type)
{
    constexpr auto service = "org.open_power.Dump.Admission";
    constexpr auto path = "/org/open_power/dump/admission";
    constexpr auto interface = "org.open_power.Dump.Admission";
    constexpr uint64_t timeoutUsec = 5'000'000;
    using Create = sdbusplus::common::com::ibm::dump::Create;
    try
    {
        auto request =
            bus.new_method_call(service, path, interface, "Validate");
        request.append(Create::convertDumpTypeToString(type));
        bus.call(request, timeoutUsec);
    }
    catch (const sdbusplus::exception_t& error)
    {
        const std::string_view name(error.name());
        lg2::error("OpenPOWER dump admission rejected the request: {ERROR}",
                   "ERROR", error);
        if (name == "xyz.openbmc_project.Dump.Create.Error.Disabled")
        {
            throw sdbusplus::xyz::openbmc_project::Dump::Create::Error::
                Disabled();
        }
        if (name == "xyz.openbmc_project.Common.Error.NotAllowed")
        {
            throw sdbusplus::xyz::openbmc_project::Common::Error::NotAllowed();
        }
        if (name == "xyz.openbmc_project.Common.Error.InvalidArgument")
        {
            using Invalid =
                sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument;
            using Argument = phosphor::logging::xyz::openbmc_project::Common::
                InvalidArgument;
            const auto value = Create::convertDumpTypeToString(type);
            phosphor::logging::elog<Invalid>(
                Argument::ARGUMENT_NAME("DUMP_TYPE"),
                Argument::ARGUMENT_VALUE(value.c_str()));
        }
        throw sdbusplus::xyz::openbmc_project::Common::Error::Unavailable();
    }
}

} // namespace openpower::dump::util
