#include "dump-extensions/openpower-dumps/op_dump_admission.hpp"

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
using openpower::dump::OpDumpTypes;
using openpower::dump::util::validateAdmission;
constexpr auto service = "org.open_power.Dump.Admission";
constexpr auto object = "/org/open_power/dump/admission";
constexpr auto interface = "org.open_power.Dump.Admission";

enum class Reply
{
    allow,
    disabled,
    notAllowed,
    unavailable,
    unexpected,
    invalidArgument,
    timeout
};

/** A separate process serves the actual RPC while PDC blocks in its call. */
class Provider
{
  public:
    explicit Provider(Reply reply)
    {
        int ready[2]{};
        int requests[2]{};
        if (::pipe2(ready, O_CLOEXEC) != 0 || ::pipe2(requests, O_CLOEXEC) != 0)
            throw std::runtime_error("cannot create provider pipes");
        child = ::fork();
        if (child < 0)
            throw std::runtime_error("cannot fork admission provider");
        if (child == 0)
        {
            ::close(ready[0]);
            ::close(requests[0]);
            try
            {
                auto bus = sdbusplus::bus::new_bus();
                Context context{reply, requests[1]};
                static const sdbusplus::vtable_t methods[] = {
                    SD_BUS_VTABLE_START(0),
                    SD_BUS_METHOD("Validate", "s", "", validate,
                                  SD_BUS_VTABLE_UNPRIVILEGED),
                    SD_BUS_VTABLE_END,
                };
                sdbusplus::server::interface_t endpoint(bus, object, interface,
                                                        methods, &context);
                bus.request_name(service);
                const char available = 'R';
                if (::write(ready[1], &available, 1) != 1)
                    ::_exit(2);
                ::close(ready[1]);
                for (;;)
                {
                    while (bus.process_discard())
                    {}
                    bus.wait(std::chrono::milliseconds(100));
                }
            }
            catch (...)
            {
                const char failed = 'E';
                ::_exit(::write(ready[1], &failed, 1) == 1 ? 3 : 4);
            }
        }
        ::close(ready[1]);
        ::close(requests[1]);
        requestFd = requests[0];
        pollfd descriptor{ready[0], POLLIN, 0};
        char state{};
        const auto available = ::poll(&descriptor, 1, 5000);
        const auto count = available > 0 ? ::read(ready[0], &state, 1) : -1;
        ::close(ready[0]);
        if (count != 1 || state != 'R')
        {
            stop();
            throw std::runtime_error("admission provider did not become ready");
        }
        ::fcntl(requestFd, F_SETFL, O_NONBLOCK);
    }
    ~Provider()
    {
        stop();
    }
    Provider(const Provider&) = delete;
    Provider& operator=(const Provider&) = delete;

    std::vector<std::string> requests()
    {
        std::string bytes;
        char buffer[512];
        for (;;)
        {
            const auto count = ::read(requestFd, buffer, sizeof(buffer));
            if (count <= 0)
                break;
            bytes.append(buffer, static_cast<size_t>(count));
        }
        std::vector<std::string> result;
        size_t first{};
        for (auto end = bytes.find('\n', first); end != std::string::npos;
             end = bytes.find('\n', first))
        {
            result.emplace_back(bytes.substr(first, end - first));
            first = end + 1;
        }
        return result;
    }

  private:
    struct Context
    {
        Reply reply;
        int requests;
    };
    static int validate(sd_bus_message* request, void* userdata,
                        sd_bus_error* error)
    {
        auto* context = static_cast<Context*>(userdata);
        const char* type{};
        const auto result = sd_bus_message_read(request, "s", &type);
        if (result < 0)
            return result;
        const auto observed = std::string(type) + '\n';
        if (::write(context->requests, observed.data(), observed.size()) !=
            static_cast<ssize_t>(observed.size()))
            return -EIO;
        const char* failure{};
        switch (context->reply)
        {
            case Reply::allow:
                return sd_bus_reply_method_return(request, "");
            case Reply::disabled:
                failure = "xyz.openbmc_project.Dump.Create.Error.Disabled";
                break;
            case Reply::notAllowed:
                failure = "xyz.openbmc_project.Common.Error.NotAllowed";
                break;
            case Reply::unavailable:
                failure = "xyz.openbmc_project.Common.Error.Unavailable";
                break;
            case Reply::invalidArgument:
                failure = "xyz.openbmc_project.Common.Error.InvalidArgument";
                break;
            case Reply::unexpected:
                failure = "org.example.Admission.Unexpected";
                break;
            case Reply::timeout:
                return 1; // Deliberately retain a live provider with no reply.
        }
        return sd_bus_error_set_const(error, failure,
                                      "test admission rejection");
    }
    void stop()
    {
        if (child > 0)
        {
            ::kill(child, SIGTERM);
            while (::waitpid(child, nullptr, 0) < 0 && errno == EINTR)
            {}
            child = -1;
        }
        if (requestFd >= 0)
        {
            ::close(requestFd);
            requestFd = -1;
        }
    }
    pid_t child = -1;
    int requestFd = -1;
};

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

TEST(AdmissionRpc, PreservesDeclaredInvalidArgument)
{
    Provider provider(Reply::invalidArgument);
    auto bus = sdbusplus::bus::new_bus();
    EXPECT_THROW(
        validateAdmission(bus, OpDumpTypes::System),
        sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument);
}
