#pragma once

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <system_error>

namespace phosphor::dump
{

/** A failed write before replacement differs from a visible replacement whose
 * parent-directory durability could not be confirmed. */
enum class PersistenceResult
{
    notCommitted,
    durabilityUnknown,
    durable,
};

class MetadataDurabilityError : public std::system_error
{
  public:
    explicit MetadataDurabilityError(std::error_code error) :
        std::system_error(error, "metadata replaced; directory sync failed")
    {}
};

/** @brief Atomically replace and durably commit a JSON metadata file.
 *
 * Throws on failure. MetadataDurabilityError means replacement is already
 * visible; callers must not interpret it as retention of the old record.
 * An existing committed record is retained until rename;
 * failed temporary files are removed without deleting earlier metadata.
 */
void writeJsonAtomically(const std::filesystem::path& path,
                         const nlohmann::json& metadata);

} // namespace phosphor::dump
