#pragma once

#include <sdbusplus/bus.hpp>
#include <sdbusplus/server/interface.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace phosphor::dump
{

enum class DumpAction
{
    Delete,
    Offload,
};

/** @brief Report successful entry actions on the manager's event loop. */
class ActionReporter
{
  public:
    ActionReporter(sdbusplus::bus_t& bus, const char* root);
    ~ActionReporter();
    ActionReporter(const ActionReporter&) = delete;
    ActionReporter& operator=(const ActionReporter&) = delete;

    static void report(DumpAction action, const std::string& path, uint32_t id,
                       const std::filesystem::path& file) noexcept;

  private:
    void send(DumpAction action, const std::string& path, uint32_t id,
              const std::filesystem::path& file);

    sdbusplus::server::interface_t interface;
    std::string session;
    uint64_t sequence = 0;
};

} // namespace phosphor::dump
