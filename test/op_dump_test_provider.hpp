// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sdbusplus/server/interface.hpp>

#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>

namespace dump_test
{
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

} // namespace dump_test
