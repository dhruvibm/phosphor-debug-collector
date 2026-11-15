#pragma once

#include "op_dump_types.hpp"

#include <sdbusplus/bus.hpp>

namespace openpower::dump::util
{

/** @brief Delegate platform eligibility without starting collection.
 *
 * Normal requests require the independent ODC provider. Entry-only
 * registration bypasses this call in the factory. Service absence, timeout
 * and unexpected transport failures become Unavailable before publication.
 */
void validateAdmission(sdbusplus::bus_t& bus, OpDumpTypes type);

} // namespace openpower::dump::util
