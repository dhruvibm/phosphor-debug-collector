#pragma once

#include "dump_manager.hpp"

#include <nlohmann/json.hpp>
#include <xyz/openbmc_project/Dump/Create/common.hpp>

#include <array>
#include <string_view>

namespace phosphor::dump
{

/** Preserve the six original request fields independently of effective
 * defaults. Missing fields are null; an explicitly empty value remains an empty
 * string. JSON values are never interpreted as shell syntax by the collector.
 */
inline std::string serializeCreateDumpParameters(const DumpCreateParams& params,
                                                 std::string_view profile)
{
    using Create = sdbusplus::common::xyz::openbmc_project::dump::Create;
    using Parameter = Create::CreateParameters;
    constexpr std::array fields{
        std::pair{"DumpType", Parameter::DumpType},
        std::pair{"ErrorType", Parameter::ErrorType},
        std::pair{"EventId", Parameter::EventId},
        std::pair{"FilePath", Parameter::FilePath},
        std::pair{"OriginatorId", Parameter::OriginatorId},
        std::pair{"OriginatorType", Parameter::OriginatorType},
    };
    nlohmann::json snapshot{
        {"version", 1},
        {"requested", nlohmann::json::object()},
        {"effective", {{"collectionProfile", profile}}},
    };
    for (const auto& [name, field] : fields)
    {
        auto& value = snapshot["requested"][name];
        auto it = params.find(Create::convertCreateParametersToString(field));
        if (it != params.end())
        {
            std::visit([&value](const auto& raw) { value = raw; }, it->second);
        }
    }
    return snapshot.dump();
}

} // namespace phosphor::dump
