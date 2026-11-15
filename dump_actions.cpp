#include "dump_actions.hpp"

#include <systemd/sd-id128.h>

#include <phosphor-logging/lg2.hpp>

#include <format>
#include <stdexcept>
#include <system_error>

namespace phosphor::dump
{
namespace
{
constexpr auto actionsInterface = "xyz.openbmc_project.Dump.Actions";
const sdbusplus::vtable_t actionsVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_SIGNAL("Completed", "ssous", 0),
    SD_BUS_VTABLE_END,
};

// The manager dispatches entry operations on a single D-Bus event loop.
ActionReporter* activeReporter = nullptr;
} // namespace

ActionReporter::ActionReporter(sdbusplus::bus_t& bus, const char* root) :
    interface(bus, root, actionsInterface, actionsVtable, this)
{
    if (activeReporter != nullptr)
    {
        throw std::logic_error("Only one dump action reporter may be active");
    }
    sd_id128_t id;
    auto result = sd_id128_randomize(&id);
    if (result < 0)
    {
        throw std::system_error(-result, std::generic_category(),
                                "generate dump action session");
    }
    char buffer[SD_ID128_STRING_MAX];
    session = sd_id128_to_string(id, buffer);
    activeReporter = this;
    interface.emit_added();
}

ActionReporter::~ActionReporter()
{
    activeReporter = nullptr;
}

void ActionReporter::report(DumpAction action, const std::string& path,
                            uint32_t id,
                            const std::filesystem::path& file) noexcept
{
    if (activeReporter == nullptr)
    {
        return;
    }
    try
    {
        activeReporter->send(action, path, id, file);
    }
    catch (const std::exception& error)
    {
        // The operation has already succeeded. Notification failure must not
        // turn that result into an error or fabricate a PEL in this service.
        lg2::error("Failed to publish dump action for {PATH}: {ERROR}", "PATH",
                   path, "ERROR", error);
    }
}

void ActionReporter::send(DumpAction action, const std::string& path,
                          uint32_t id, const std::filesystem::path& file)
{
    auto signal = interface.new_signal("Completed");
    signal.append(
        std::format("{}:{}", session, ++sequence),
        std::string(action == DumpAction::Delete ? "Delete" : "Offload"),
        sdbusplus::object_path(path), id, file.filename().string());
    signal.signal_send();
}

} // namespace phosphor::dump
