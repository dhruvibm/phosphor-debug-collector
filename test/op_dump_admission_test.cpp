#include "dump-extensions/openpower-dumps/op_dump_admission.hpp"
#include "op_dump_test_provider.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sdbusplus/server/interface.hpp>
#include <xyz/openbmc_project/Common/error.hpp>
#include <xyz/openbmc_project/Dump/Create/error.hpp>

#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using dump_test::Provider;
using dump_test::Reply;
using openpower::dump::OpDumpTypes;
using openpower::dump::util::validateAdmission;

TEST(AdmissionRpc, AllowsEverySupportedQualifiedDumpType)
{
    Provider provider(Reply::allow);
    auto bus = sdbusplus::bus::new_bus();
    for (const auto type : {OpDumpTypes::System, OpDumpTypes::Resource,
                            OpDumpTypes::Hostboot, OpDumpTypes::Hardware,
                            OpDumpTypes::SBE, OpDumpTypes::MemoryBufferSBE})
        EXPECT_NO_THROW(validateAdmission(bus, type));
    EXPECT_EQ(provider.requests(),
              (std::vector<std::string>{
                  "com.ibm.Dump.Create.DumpType.System",
                  "com.ibm.Dump.Create.DumpType.Resource",
                  "com.ibm.Dump.Create.DumpType.Hostboot",
                  "com.ibm.Dump.Create.DumpType.Hardware",
                  "com.ibm.Dump.Create.DumpType.SBE",
                  "com.ibm.Dump.Create.DumpType.MemoryBufferSBE"}));
}

TEST(AdmissionRpc, PreservesDeclaredDisabled)
{
    Provider provider(Reply::disabled);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(
        validateAdmission(bus, OpDumpTypes::Hardware),
        sdbusplus::xyz::openbmc_project::Dump::Create::Error::Disabled);
}
TEST(AdmissionRpc, PreservesDeclaredNotAllowed)
{
    Provider provider(Reply::notAllowed);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(validateAdmission(bus, OpDumpTypes::System),
                 sdbusplus::xyz::openbmc_project::Common::Error::NotAllowed);
}
TEST(AdmissionRpc, PreservesDeclaredUnavailable)
{
    Provider provider(Reply::unavailable);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(validateAdmission(bus, OpDumpTypes::Resource),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
}
TEST(AdmissionRpc, PreservesDeclaredInvalidArgument)
{
    Provider provider(Reply::invalidArgument);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(
        validateAdmission(bus, OpDumpTypes::System),
        sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument);
}
TEST(AdmissionRpc, MapsUnexpectedProviderErrorToUnavailable)
{
    Provider provider(Reply::unexpected);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(validateAdmission(bus, OpDumpTypes::SBE),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
}
TEST(AdmissionRpc, AbsentProviderFailsClosed)
{
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(validateAdmission(bus, OpDumpTypes::System),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
}
TEST(AdmissionRpc, SilentProviderTimesOutWithinConfiguredBound)
{
    Provider provider(Reply::timeout);
    auto bus = sdbusplus::bus::new_bus();
    const auto start = std::chrono::steady_clock::now();
    EXPECT_THROW(validateAdmission(bus, OpDumpTypes::System),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_GE(elapsed, std::chrono::milliseconds(4500));
    EXPECT_LT(elapsed, std::chrono::seconds(8));
    EXPECT_EQ(provider.requests(),
              std::vector<std::string>{"com.ibm.Dump.Create.DumpType.System"});
}
} // namespace
