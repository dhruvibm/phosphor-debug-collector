#pragma once

#include "dump_entry.hpp"
#include "op_dump_consts.hpp"

#include <systemd/sd-event.h>

#include <com/ibm/Dump/Create/common.hpp>
#include <com/ibm/Dump/Entry/Hardware/server.hpp>
#include <com/ibm/Dump/Entry/Hostboot/server.hpp>
#include <com/ibm/Dump/Entry/Resource/server.hpp>
#include <com/ibm/Dump/Entry/SBE/server.hpp>
#include <nlohmann/json.hpp>
#include <org/open_power/Logging/PEL/PELID/server.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/server/object.hpp>
#include <xyz/openbmc_project/Dump/Entry/System/server.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace openpower::dump
{

using originatorTypes = sdbusplus::xyz::openbmc_project::Common::server::
    OriginatedBy::OriginatorTypes;

/** @brief OpenPOWER properties not covered by the common serialization. */
struct EntryMetadata
{
    std::optional<uint32_t> systemImpact;
    std::optional<std::string> userChallenge;
    std::optional<std::string> vspString;
    std::optional<uint64_t> errorLogId;
    std::optional<uint64_t> failingUnitId;
    std::optional<std::string> acfPath;
    std::optional<std::string> dumpFilesPath;
    std::optional<std::string> sbeTrigger;
};

/** @class Entry
 *  @brief File-backed base entry for OpenPOWER dumps.
 */
using PELIDIntf = sdbusplus::server::object_t<
    sdbusplus::org::open_power::Logging::PEL::server::PELID>;

class Entry : public virtual phosphor::dump::Entry, public PELIDIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    virtual ~Entry() = default;

    /** @brief Construct an OpenPOWER dump entry.
     *  @param[in] bus D-Bus connection.
     *  @param[in] objPath D-Bus object path.
     *  @param[in] dumpId Unique dump identifier.
     *  @param[in] timeStamp Dump creation timestamp.
     *  @param[in] fileSize Dump file size.
     *  @param[in] file Dump file path.
     *  @param[in] status Dump operation status.
     *  @param[in] originatorId Dump originator identifier.
     *  @param[in] originatorType Dump originator type.
     *  @param[in] parent Parent dump manager.
     */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          const std::filesystem::path& file,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              file, status, originatorId, originatorType,
                              parent),
        PELIDIntf(bus, objPath.c_str(), PELIDIntf::action::defer_emit)
    {}

    /** @brief Construct a silently registered entry for restoration. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        PELIDIntf(bus, objPath.c_str(), PELIDIntf::action::defer_emit)
    {}

    using phosphor::dump::Entry::status;
    phosphor::dump::OperationStatus status(
        phosphor::dump::OperationStatus value) override;

    /** @brief Delete the local dump and its D-Bus entry. */
    void delete_() override;

    /** @brief Offload the local dump file. */
    void initiateOffload(std::string uri) override;

    /** @brief Serialize common and OpenPOWER-specific properties. */
    void serialize() override;

    /** @brief Restore common and OpenPOWER-specific properties. */
    void deserialize(const std::filesystem::path& dumpPath) override;

    /** @brief Set the storage reservation before initial persistence. */
    void setDirectory(std::filesystem::path directoryValue)
    {
        directory = std::move(directoryValue);
    }

    /** @brief Only active and staged reservations can receive a dump. */
    bool awaitingFile() const;

    /** @brief Check for a missed publication, arming a watch first when
     *         an event loop is supplied. Returns true for a new watch.
     */
    bool reconcile(sd_event* event);

    /** @brief Commit the file and all metadata before publishing Completed. */
    void update(uint64_t timeStamp, uint64_t fileSize,
                const std::filesystem::path& filePath);

    /** @brief Restore legacy completed files without collection replay. */
    void restoreFile(uint64_t timeStamp, uint64_t fileSize,
                     const std::filesystem::path& filePath);

    /** @brief Whether a complete versioned reservation was restored. */
    bool restoredRecord() const
    {
        return recordRestored;
    }

    /** @brief Persist current state with a caller-supplied terminal status. */
    phosphor::dump::PersistenceResult persistState(
        phosphor::dump::OperationStatus persistedStatus) override;

  protected:
    /** @brief Return properties owned by the derived dump interface. */
    virtual EntryMetadata getMetadata() const
    {
        return {};
    }

    /** @brief Apply properties owned by the derived dump interface. */
    virtual void restoreMetadata(const EntryMetadata& /*metadata*/) {}

    virtual void prepareCompletion() {}

  private:
    std::unique_ptr<sd_event_source, decltype(&sd_event_source_unref)>
        fileWatch{nullptr, sd_event_source_unref};
    void updateWatch(sd_event* event);
    void checkPublication(const char* name = nullptr);
    bool stateNeedsConfirmation = false;
    std::filesystem::path directory;
    bool recordRestored = false;
    nlohmann::json snapshot(phosphor::dump::OperationStatus state,
                            const std::filesystem::path& path,
                            uint64_t fileSize, uint64_t completion) const;
    void applyFile(uint64_t timeStamp, uint64_t fileSize,
                   const std::filesystem::path& filePath);
};

namespace system
{

using SystemIntf = sdbusplus::server::object_t<
    sdbusplus::xyz::openbmc_project::Dump::Entry::server::System>;
using SystemImpact =
    sdbusplus::common::xyz::openbmc_project::dump::entry::System::SystemImpact;

/** @class Entry
 *  @brief File-backed System dump entry.
 */
class Entry : public virtual openpower::dump::Entry, public virtual SystemIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    ~Entry() = default;

    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, phosphor::dump::Manager& parent,
          uint32_t eid = 0) :
        Entry(bus, objPath, dumpId, timeStamp, fileSize, status, originatorId,
              originatorType, SystemImpact::Disruptive, std::string(), parent,
              eid)
    {}

    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, SystemImpact impact,
          std::string userChallengeValue, phosphor::dump::Manager& parent,
          uint32_t eid = 0) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              std::filesystem::path(), status, originatorId,
                              originatorType, parent),
        openpower::dump::Entry(bus, objPath, dumpId, timeStamp, fileSize,
                               std::filesystem::path(), status, originatorId,
                               originatorType, parent),
        SystemIntf(bus, objPath.c_str(), SystemIntf::action::defer_emit)
    {
        sourceDumpId(INVALID_SOURCE_ID, true);
        pelid(eid, true);
        systemImpact(impact, true);
        userChallenge(std::move(userChallengeValue), true);
    }

    /** @brief Construct a restored System entry without InterfacesAdded. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        openpower::dump::Entry(bus, objPath, dumpId, parent),
        SystemIntf(bus, objPath.c_str(), SystemIntf::action::defer_emit)
    {
        sourceDumpId(INVALID_SOURCE_ID, true);
        systemImpact(SystemImpact::Disruptive, true);
    }

  protected:
    EntryMetadata getMetadata() const override
    {
        EntryMetadata metadata;
        metadata.systemImpact = static_cast<uint32_t>(systemImpact());
        metadata.userChallenge = userChallenge();
        return metadata;
    }

    void restoreMetadata(const EntryMetadata& metadata) override
    {
        if (metadata.systemImpact.has_value())
        {
            systemImpact(
                static_cast<SystemImpact>(metadata.systemImpact.value()), true);
        }
        if (metadata.userChallenge.has_value())
        {
            userChallenge(metadata.userChallenge.value(), true);
        }
    }
};

} // namespace system

namespace resource
{

using ResourceIntf = sdbusplus::server::object_t<
    sdbusplus::com::ibm::Dump::Entry::server::Resource>;

/** @class Entry
 *  @brief File-backed Resource dump entry.
 */
class Entry : public virtual openpower::dump::Entry, public virtual ResourceIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    ~Entry() = default;

    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize, std::string vspSelector,
          std::string userChallengeValue, std::string acfPathValue,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, phosphor::dump::Manager& parent,
          uint32_t eid = 0) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              std::filesystem::path(), status, originatorId,
                              originatorType, parent),
        openpower::dump::Entry(bus, objPath, dumpId, timeStamp, fileSize,
                               std::filesystem::path(), status, originatorId,
                               originatorType, parent),
        ResourceIntf(bus, objPath.c_str(), ResourceIntf::action::defer_emit)
    {
        sourceDumpId(INVALID_SOURCE_ID, true);
        pelid(eid, true);
        vspString(std::move(vspSelector), true);
        userChallenge(std::move(userChallengeValue), true);
        acfPath(std::move(acfPathValue), true);
    }

    /** @brief Construct a restored Resource entry without InterfacesAdded. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        openpower::dump::Entry(bus, objPath, dumpId, parent),
        ResourceIntf(bus, objPath.c_str(), ResourceIntf::action::defer_emit)
    {
        sourceDumpId(INVALID_SOURCE_ID, true);
    }

  protected:
    EntryMetadata getMetadata() const override
    {
        EntryMetadata metadata;
        metadata.userChallenge = userChallenge();
        metadata.vspString = vspString();
        metadata.acfPath = acfPath();
        return metadata;
    }

    void prepareCompletion() override
    {
        dumpRequestStatus(HostResponse::Success, !published);
    }

    void restoreMetadata(const EntryMetadata& metadata) override
    {
        if (metadata.acfPath)
            acfPath(*metadata.acfPath, true);
        if (metadata.userChallenge.has_value())
        {
            userChallenge(metadata.userChallenge.value(), true);
        }
        if (metadata.vspString.has_value())
        {
            vspString(metadata.vspString.value(), true);
        }
    }
};

} // namespace resource

namespace hostboot
{

using HostbootIntf = sdbusplus::server::object_t<
    sdbusplus::com::ibm::Dump::Entry::server::Hostboot>;

/** @class Entry
 *  @brief File-backed Hostboot dump entry.
 */
class Entry : public virtual openpower::dump::Entry, public virtual HostbootIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    ~Entry() = default;

    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          const std::filesystem::path& file,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, uint64_t errorLogIdValue,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              file, status, originatorId, originatorType,
                              parent),
        openpower::dump::Entry(bus, objPath, dumpId, timeStamp, fileSize, file,
                               status, originatorId, originatorType, parent),
        HostbootIntf(bus, objPath.c_str(), HostbootIntf::action::defer_emit)
    {
        errorLogId(errorLogIdValue, true);
        pelid(static_cast<uint32_t>(errorLogIdValue), true);
    }

    /** @brief Construct a restored Hostboot entry without InterfacesAdded. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        openpower::dump::Entry(bus, objPath, dumpId, parent),
        HostbootIntf(bus, objPath.c_str(), HostbootIntf::action::defer_emit)
    {}

  protected:
    EntryMetadata getMetadata() const override
    {
        EntryMetadata metadata;
        metadata.errorLogId = errorLogId();
        return metadata;
    }

    void restoreMetadata(const EntryMetadata& metadata) override
    {
        if (metadata.errorLogId.has_value())
        {
            errorLogId(metadata.errorLogId.value(), true);
        }
    }
};

} // namespace hostboot

namespace hardware
{

using HardwareIntf = sdbusplus::server::object_t<
    sdbusplus::com::ibm::Dump::Entry::server::Hardware>;

/** @class Entry
 *  @brief File-backed Hardware dump entry.
 */
class Entry : public virtual openpower::dump::Entry, public virtual HardwareIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    ~Entry() = default;

    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          const std::filesystem::path& file,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, uint64_t errorLogIdValue,
          uint64_t failingUnitIdValue, phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              file, status, originatorId, originatorType,
                              parent),
        openpower::dump::Entry(bus, objPath, dumpId, timeStamp, fileSize, file,
                               status, originatorId, originatorType, parent),
        HardwareIntf(bus, objPath.c_str(), HardwareIntf::action::defer_emit)
    {
        errorLogId(errorLogIdValue, true);
        pelid(static_cast<uint32_t>(errorLogIdValue), true);
        failingUnitId(failingUnitIdValue, true);
    }

    /** @brief Construct a restored Hardware entry without InterfacesAdded. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        openpower::dump::Entry(bus, objPath, dumpId, parent),
        HardwareIntf(bus, objPath.c_str(), HardwareIntf::action::defer_emit)
    {}

  protected:
    EntryMetadata getMetadata() const override
    {
        EntryMetadata metadata;
        metadata.errorLogId = errorLogId();
        metadata.failingUnitId = failingUnitId();
        return metadata;
    }

    void restoreMetadata(const EntryMetadata& metadata) override
    {
        if (metadata.errorLogId.has_value())
        {
            errorLogId(metadata.errorLogId.value(), true);
        }
        if (metadata.failingUnitId.has_value())
        {
            failingUnitId(metadata.failingUnitId.value(), true);
        }
    }
};

} // namespace hardware

namespace sbe
{

using SBEIntf =
    sdbusplus::server::object_t<sdbusplus::com::ibm::Dump::Entry::server::SBE>;
using SBEDumpTriggerType =
    sdbusplus::common::com::ibm::dump::Create::SBEDumpTriggerType;

/** @class Entry
 *  @brief File-backed SBE dump entry.
 */
class Entry : public virtual openpower::dump::Entry, public virtual SBEIntf
{
  public:
    Entry() = delete;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    Entry(Entry&&) = delete;
    Entry& operator=(Entry&&) = delete;
    ~Entry() = default;

    /** @brief Constructor for the SBE Dump Entry Object
     *  @param[in] bus - Bus to attach to.
     *  @param[in] objPath - Object path to attach to.
     *  @param[in] dumpId - Unique identifier for the dump.
     *  @param[in] timeStamp - Dump creation timestamp since the epoch.
     *  @param[in] fileSize - Size of the dump file in bytes.
     *  @param[in] file - Path to the dump file.
     *  @param[in] status - Current status of the dump.
     *  @param[in] originatorId - Identifier of the originator of the dump.
     *  @param[in] originatorType - Type of the originator.
     *  @param[in] errorLogIdValue - Associated error log identifier.
     *  @param[in] failingUnitIdValue - Identifier of the failing unit.
     *  @param[in] parent - Reference to the managing dump manager.
     *  @param[in] dumpFilesPathValue - Optional caller-provided files path.
     *  @param[in] triggerType - Optional SBE dump trigger type.
     */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          uint64_t timeStamp, uint64_t fileSize,
          const std::filesystem::path& file,
          phosphor::dump::OperationStatus status, std::string originatorId,
          originatorTypes originatorType, uint64_t errorLogIdValue,
          uint64_t failingUnitIdValue, phosphor::dump::Manager& parent,
          const std::optional<std::string>& dumpFilesPathValue,
          const std::optional<SBEDumpTriggerType>& triggerType) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, timeStamp, fileSize,
                              file, status, originatorId, originatorType,
                              parent),
        openpower::dump::Entry(bus, objPath, dumpId, timeStamp, fileSize, file,
                               status, originatorId, originatorType, parent),
        SBEIntf(bus, objPath.c_str(), SBEIntf::action::defer_emit)
    {
        errorLogId(errorLogIdValue, true);
        pelid(static_cast<uint32_t>(errorLogIdValue), true);
        failingUnitId(failingUnitIdValue, true);
        if (dumpFilesPathValue.has_value())
        {
            dumpFilesPath(*dumpFilesPathValue, true);
        }
        if (triggerType.has_value())
        {
            sbeDumpTriggerType(*triggerType, true);
        }
    }

    /** @brief Construct a restored SBE entry without InterfacesAdded. */
    Entry(sdbusplus::bus_t& bus, const std::string& objPath, uint32_t dumpId,
          phosphor::dump::Manager& parent) :
        phosphor::dump::Entry(bus, objPath.c_str(), dumpId, 0, 0,
                              std::filesystem::path(),
                              phosphor::dump::OperationStatus::InProgress,
                              std::string(), originatorTypes::Internal, parent),
        openpower::dump::Entry(bus, objPath, dumpId, parent),
        SBEIntf(bus, objPath.c_str(), SBEIntf::action::defer_emit)
    {}

  protected:
    EntryMetadata getMetadata() const override
    {
        EntryMetadata metadata;
        metadata.errorLogId = errorLogId();
        metadata.failingUnitId = failingUnitId();
        metadata.dumpFilesPath = dumpFilesPath();
        metadata.sbeTrigger = sdbusplus::common::com::ibm::dump::Create::
            convertSBEDumpTriggerTypeToString(sbeDumpTriggerType());
        return metadata;
    }

    void restoreMetadata(const EntryMetadata& metadata) override
    {
        if (metadata.dumpFilesPath)
            dumpFilesPath(*metadata.dumpFilesPath, true);
        if (metadata.sbeTrigger)
            sbeDumpTriggerType(
                sdbusplus::common::com::ibm::dump::Create::
                    convertSBEDumpTriggerTypeFromString(*metadata.sbeTrigger),
                true);
        if (metadata.errorLogId.has_value())
        {
            errorLogId(metadata.errorLogId.value(), true);
        }
        if (metadata.failingUnitId.has_value())
        {
            failingUnitId(metadata.failingUnitId.value(), true);
        }
    }
};

} // namespace sbe

} // namespace openpower::dump
