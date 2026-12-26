#include "dump-extensions/openpower-dumps/dump_manager_openpower.hpp"
#include "dump-extensions/openpower-dumps/entry_storage.hpp"
#include "dump-extensions/openpower-dumps/op_dump_util.hpp"
#include "dump-extensions/openpower-dumps/openpower_dump_entry.hpp"
#include "dump_actions.hpp"
#include "fsync_fault.hpp"
#include "op_dump_test_provider.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <sdbusplus/bus/match.hpp>
#include <sdbusplus/server/manager.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <thread>

#include <gtest/gtest.h>

namespace
{
using namespace openpower::dump;
using State = phosphor::dump::OperationStatus;
constexpr auto typeKey = "com.ibm.Dump.Create.CreateParameters.DumpType";
constexpr auto statusKey =
    "com.ibm.Dump.Create.CreateParameters.OperationStatus";
constexpr auto eidKey = "com.ibm.Dump.Create.CreateParameters.ErrorLogId";
constexpr auto resourceType = "com.ibm.Dump.Create.DumpType.Resource";
constexpr auto systemType = "com.ibm.Dump.Create.DumpType.System";
constexpr auto notStarted =
    "xyz.openbmc_project.Common.Progress.OperationStatus.NotStarted";

struct InotifyUsage
{
    size_t instances = 0;
    size_t watches = 0;
};

// Distinguish the per-user instance limit from individual directory watches.
InotifyUsage inotifyUsage()
{
    InotifyUsage usage;
    for (const auto& fd : std::filesystem::directory_iterator("/proc/self/fd"))
    {
        if (std::filesystem::read_symlink(fd.path()) != "anon_inode:inotify")
            continue;
        ++usage.instances;
        std::ifstream info("/proc/self/fdinfo" / fd.path().filename());
        EXPECT_TRUE(info.is_open());
        for (std::string line; std::getline(info, line);)
            if (line.starts_with("inotify wd:"))
                ++usage.watches;
    }
    return usage;
}

class TestManager : public Manager
{
  public:
    TestManager(sdbusplus::bus_t& bus, const phosphor::dump::EventPtr& event,
                const char* path, const std::string& base,
                const std::filesystem::path& directory) :
        OpDumpIfaces(bus, path), phosphor::dump::Manager(bus, path, base),
        Manager(bus, event, path, base, directory)
    {}
    phosphor::dump::Entry& at(uint32_t id)
    {
        return *entries.at(id);
    }
    size_t count() const
    {
        return entries.size();
    }
};

class Entries : public testing::Test
{
  protected:
    void SetUp() override
    {
        char directory[] = "/tmp/pdc-entry-test-XXXXXX";
        root = ::mkdtemp(directory);
        bus = std::make_unique<sdbusplus::bus_t>(sdbusplus::bus::new_default());
        sd_event* value{};
        ASSERT_GE(sd_event_default(&value), 0);
        event.reset(value);
        bus->attach_event(event.get(), SD_EVENT_PRIORITY_NORMAL);
        objects = std::make_unique<sdbusplus::server::manager_t>(
            *bus, "/xyz/openbmc_project/dump");
        reporter = std::make_unique<phosphor::dump::ActionReporter>(
            *bus, "/xyz/openbmc_project/dump");
    }
    void TearDown() override
    {
        dump_test::clearSyncFault();
        reporter.reset();
        objects.reset();
        bus->detach_event();
        bus.reset();
        event.reset();
        std::filesystem::remove_all(root);
    }
    std::unique_ptr<TestManager> manager()
    {
        auto result = std::make_unique<TestManager>(
            *bus, event, "/xyz/openbmc_project/dump/system",
            "/xyz/openbmc_project/dump/system/entry", root);
        result->restore();
        return result;
    }
    static phosphor::dump::DumpCreateParams staged(bool resource = true)
    {
        return {{typeKey, std::string(resource ? resourceType : systemType)},
                {statusKey, std::string(notStarted)}};
    }
    uint32_t create(TestManager& manager,
                    phosphor::dump::DumpCreateParams params)
    {
        const auto path = manager.createDump(std::move(params));
        return *storage::parseEntryId(
            std::filesystem::path(path.str).filename().string());
    }
    std::filesystem::path artifact(uint32_t id, bool resource = true,
                                   std::string date = "20261115123456")
    {
        const auto text = std::format("{:08X}", id);
        const auto path = root / text /
                          ((resource ? "RSCDUMP.SERIAL." : "SYSDUMP.SERIAL.") +
                           text + "." + date);
        std::ofstream(path) << "real dump payload";
        return path;
    }
    void pump(unsigned count = 30)
    {
        for (unsigned i = 0; i < count; ++i)
            ASSERT_GE(sd_event_run(event.get(), 1000), 0);
    }
    void runClient(const std::function<void(sdbusplus::bus_t&)>& operation)
    {
        std::atomic<bool> done{false};
        std::exception_ptr failure;
        std::jthread requester([&] {
            try
            {
                auto client = sdbusplus::bus::new_bus();
                operation(client);
            }
            catch (...)
            {
                failure = std::current_exception();
            }
            done = true;
        });
        while (!done)
            EXPECT_GE(sd_event_run(event.get(), 10000), 0);
        requester.join();
        if (failure)
            std::rethrow_exception(failure);
    }
    static void drain(sdbusplus::bus_t& connection)
    {
        for (unsigned i = 0; i < 30; ++i)
        {
            connection.process_discard();
            connection.wait(std::chrono::microseconds(1000));
        }
    }
    std::filesystem::path root;
    std::unique_ptr<sdbusplus::bus_t> bus;
    phosphor::dump::EventPtr event;
    std::unique_ptr<sdbusplus::server::manager_t> objects;
    std::unique_ptr<phosphor::dump::ActionReporter> reporter;
};

TEST(EntryParameters, RestrictedInitialStatus)
{
    EXPECT_EQ(util::extractDumpParameters({}).status, State::InProgress);
    for (const auto type : {resourceType, systemType})
    {
        phosphor::dump::DumpCreateParams params{
            {typeKey, std::string(type)}, {statusKey, std::string(notStarted)}};
        EXPECT_EQ(util::extractDumpParameters(params).status,
                  State::NotStarted);
        for (const auto invalid : {"Completed", "Failed", "Aborted", "invalid"})
        {
            params[statusKey] =
                std::string(
                    "xyz.openbmc_project.Common.Progress.OperationStatus.") +
                invalid;
            EXPECT_THROW(util::extractDumpParameters(params), std::exception);
        }
        params[statusKey] = uint64_t{1};
        EXPECT_THROW(util::extractDumpParameters(params), std::exception);
    }
    phosphor::dump::DumpCreateParams params{
        {typeKey, std::string("com.ibm.Dump.Create.DumpType.Hostboot")},
        {statusKey, std::string(notStarted)}};
    EXPECT_THROW(util::extractDumpParameters(params), std::exception);
    params = {{typeKey, std::string(systemType)},
              {eidKey, uint64_t{0x100000000}}};
    EXPECT_THROW(util::extractDumpParameters(params), std::exception);
    constexpr auto fidKey =
        "com.ibm.Dump.Create.CreateParameters.FailingUnitId";
    params = {{typeKey, std::string(systemType)},
              {fidKey, uint64_t{0x100000000}}};
    EXPECT_THROW(util::extractDumpParameters(params), std::exception);
    params[fidKey] = uint64_t{UINT32_MAX};
    EXPECT_EQ(util::extractDumpParameters(params).fid, uint64_t{UINT32_MAX});
}

TEST_F(Entries, PendingReservationPreservesTypeAssociationAndTimestamp)
{
    uint32_t id{};
    uint64_t start{};
    {
        auto current = manager();
        auto params = staged();
        params[eidKey] = uint64_t{0x12345678};
        params["com.ibm.Dump.Create.CreateParameters.ACFPath"] =
            std::string("/tmp/acf");
        id = create(*current, params);
        EXPECT_EQ(id & DUMP_ID_TYPE_MASK, RESOURCE_DUMP_ID_PREFIX);
        start = current->at(id).startTime();
        EXPECT_GT(start, 0);
        EXPECT_EQ(current->at(id).status(), State::NotStarted);
    }
    auto restored = manager();
    EXPECT_EQ(restored->count(), 1);
    EXPECT_EQ(restored->at(id).startTime(), start);
    EXPECT_EQ(restored->at(id).status(), State::NotStarted);
    auto& resource = dynamic_cast<resource::Entry&>(restored->at(id));
    EXPECT_EQ(resource.pelid(), 0x12345678);
    EXPECT_EQ(resource.acfPath(), "/tmp/acf");
    EXPECT_GT(create(*restored, staged()) & DUMP_ID_VALUE_MASK,
              id & DUMP_ID_VALUE_MASK);
}

TEST_F(Entries, NormalSystemRequiresAdmissionBeforeAllocatingAnEntry)
{
    auto current = manager();
    const std::string service(bus->get_unique_name());
    std::string response;
    runClient([&](sdbusplus::bus_t& client) {
        auto method = client.new_method_call(
            service.c_str(), "/xyz/openbmc_project/dump/system",
            "xyz.openbmc_project.Dump.Create", "CreateDump");
        phosphor::dump::DumpCreateParams params{
            {typeKey, std::string(systemType)}};
        method.append(params);
        try
        {
            client.call(method, 1000000);
            response = "unexpected-success";
        }
        catch (const sdbusplus::exception::SdBusError& error)
        {
            response = error.name();
        }
    });
    EXPECT_EQ(response, "xyz.openbmc_project.Common.Error.Unavailable");
    EXPECT_EQ(current->count(), 0);
    EXPECT_EQ(storage::readHighWater(root), 0);
    const auto id = create(*current, staged(false));
    EXPECT_EQ(id, SYSTEM_DUMP_ID_PREFIX | uint32_t{1});
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
}

TEST_F(Entries, UnsupportedAndIncompleteRequestsFailBeforePlatformAdmission)
{
    auto current = manager();
    const std::string service(bus->get_unique_name());
    for (const auto& params : std::vector<phosphor::dump::DumpCreateParams>{
             {{typeKey, std::string("com.ibm.Dump.Create.DumpType.SPPE")},
              {eidKey, uint64_t{1}},
              {"com.ibm.Dump.Create.CreateParameters.FailingUnitId",
               uint64_t{2}}},
             {{typeKey, std::string("com.ibm.Dump.Create.DumpType.Hardware")}},
             {{typeKey, std::string("com.ibm.Dump.Create.DumpType.Hardware")},
              {eidKey, uint64_t{1}},
              {"com.ibm.Dump.Create.CreateParameters.FailingUnitId",
               uint64_t{0x100000000}}},
             {{typeKey, std::string("com.ibm.Dump.Create.DumpType.Hostboot")}},
             {{typeKey, std::string("com.ibm.Dump.Create.DumpType.SBE")},
              {eidKey, uint64_t{1}}},
         })
    {
        std::string response;
        runClient([&](sdbusplus::bus_t& client) {
            auto method = client.new_method_call(
                service.c_str(), "/xyz/openbmc_project/dump/system",
                "xyz.openbmc_project.Dump.Create", "CreateDump");
            method.append(params);
            try
            {
                client.call(method, 1000000);
                response = "unexpected-success";
            }
            catch (const sdbusplus::exception::SdBusError& error)
            {
                response = error.name();
            }
        });
        EXPECT_EQ(response, "xyz.openbmc_project.Common.Error.InvalidArgument");
    }
    EXPECT_EQ(current->count(), 0);
    EXPECT_EQ(storage::readHighWater(root), 0);
}

TEST_F(Entries, EntryOnlySystemMakesNoPlatformCalls)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    EXPECT_EQ(id & DUMP_ID_TYPE_MASK, SYSTEM_DUMP_ID_PREFIX);
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
}

TEST_F(Entries, DeletedReservationDoesNotReuseIdentifier)
{
    uint32_t id{};
    {
        auto current = manager();
        id = create(*current, staged());
        current->at(id).delete_();
        EXPECT_EQ(current->count(), 0);
        EXPECT_FALSE(std::filesystem::exists(root / std::format("{:08X}", id)));
    }
    auto restored = manager();
    EXPECT_GT(create(*restored, staged()) & DUMP_ID_VALUE_MASK,
              id & DUMP_ID_VALUE_MASK);
}

TEST_F(Entries, ResourceCompletionAndReplayAreDurable)
{
    uint32_t id{};
    uint64_t start{};
    std::filesystem::path file;
    {
        auto current = manager();
        id = create(*current, staged());
        start = current->at(id).startTime();
        file = artifact(id);
        pump();
        auto& entry = dynamic_cast<resource::Entry&>(current->at(id));
        ASSERT_EQ(entry.status(), State::Completed);
        EXPECT_EQ(entry.startTime(), start);
        EXPECT_EQ(entry.dumpRequestStatus(),
                  resource::Entry::HostResponse::Success);
        const auto record = storage::readJson(
            file.parent_path() / ".preserve" / OP_SERIAL_FILE);
        EXPECT_EQ(
            record.at("status"),
            "xyz.openbmc_project.Common.Progress.OperationStatus.Completed");
        auto handle = entry.getFileHandle();
        char content[32]{};
        ASSERT_GT(::read(handle, content, sizeof(content)), 0);
        EXPECT_EQ(std::string(content), "real dump payload");
        std::ofstream(file, std::ios::app) << "changed";
        pump();
        EXPECT_EQ(entry.size(), 17);
    }
    // A changed committed artifact must be retained without fabricating a
    // valid completed entry from mismatching durable metadata.
    auto restored = manager();
    EXPECT_EQ(restored->count(), 0);
    EXPECT_TRUE(std::filesystem::exists(file));
}

TEST_F(Entries, PersistenceFailureRetainsPendingStateAndCanRetry)
{
    auto current = manager();
    const auto id = create(*current, staged());
    const auto metadata =
        root / std::format("{:08X}", id) / ".preserve" / OP_SERIAL_FILE;
    const auto previous = storage::readJson(metadata);
    std::filesystem::remove(metadata);
    std::filesystem::create_directory(metadata);
    const auto file = artifact(id);
    pump();
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
    EXPECT_TRUE(std::filesystem::exists(file));
    std::filesystem::remove(metadata);
    storage::writeJson(metadata, previous);
    // A duplicate final-file close is a legitimate replay after IO recovery.
    std::ofstream(file, std::ios::app).close();
    pump();
    EXPECT_EQ(current->at(id).status(), State::Completed);
}

TEST_F(Entries, HistoricalDirectoriesDoNotConsumeInotifyInstances)
{
    // Include both legacy artifacts and directories without a usable record.
    constexpr uint32_t completed = 130;
    for (uint32_t index = 1; index <= 1139; ++index)
    {
        const auto id = SYSTEM_DUMP_ID_PREFIX | index;
        std::filesystem::create_directory(root / std::format("{:08X}", id));
        if (index <= completed)
            artifact(id, false);
    }
    const auto before = inotifyUsage();
    auto restored = manager();
    ASSERT_EQ(restored->count(), completed);
    EXPECT_EQ(storage::readHighWater(root), 1139);
    EXPECT_EQ(inotifyUsage().watches, before.watches);
    EXPECT_EQ(inotifyUsage().instances, before.instances);
}

TEST_F(Entries, PendingEntriesShareInotifyAndReleaseWatches)
{
    const auto before = inotifyUsage();
    auto current = manager();
    const auto system = create(*current, staged(false));
    const auto resource = create(*current, staged());
    current.reset();
    auto restored = manager();
    const auto active = inotifyUsage();
    EXPECT_EQ(active.instances, before.instances + 1);
    EXPECT_EQ(active.watches, before.watches + 2);

    artifact(system, false);
    pump();
    ASSERT_EQ(restored->at(system).status(), State::Completed);
    EXPECT_EQ(inotifyUsage().watches, before.watches + 1);
    restored->at(resource).status(State::Failed);
    EXPECT_EQ(inotifyUsage().watches, before.watches);
    restored->at(resource).status(State::InProgress);
    EXPECT_EQ(inotifyUsage().watches, before.watches + 1);
    restored->at(resource).delete_();
    EXPECT_EQ(inotifyUsage().watches, before.watches);
}

TEST_F(Entries, LargePendingRestoreScansBeyondTheFirstWatchBatch)
{
    // Model a backlog larger than the BMC's soft limit of 1024 open files.
    constexpr uint32_t pending = 1139;
    auto current = manager();
    const auto first = create(*current, staged(false));
    current.reset();
    auto record = storage::readJson(
        root / std::format("{:08X}", first) / ".preserve" / OP_SERIAL_FILE);
    for (uint32_t index = 1; index < pending; ++index)
    {
        const auto id = first + index;
        record["dumpId"] = id;
        const auto directory = root / std::format("{:08X}", id) / ".preserve";
        std::filesystem::create_directories(directory);
        std::ofstream(directory / OP_SERIAL_FILE) << record;
    }

    const auto before = inotifyUsage();
    auto restored = manager();
    ASSERT_EQ(restored->count(), pending);
    const auto initial = inotifyUsage();
    EXPECT_EQ(initial.instances, before.instances + 1);
    EXPECT_GT(initial.watches, before.watches);
    EXPECT_LT(initial.watches, before.watches + 1024);

    // The last reservation has no watch yet. Its only publication must be
    // picked up by the next periodic scan, without a second close event.
    const auto last = first + pending - 1;
    artifact(last, false);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (restored->at(last).status() != State::Completed &&
           std::chrono::steady_clock::now() < deadline)
        ASSERT_GE(sd_event_run(event.get(), 100000), 0);
    EXPECT_EQ(restored->at(last).status(), State::Completed);
    EXPECT_EQ(inotifyUsage().instances, initial.instances);
    EXPECT_GT(inotifyUsage().watches, initial.watches);
}

TEST_F(Entries, ReplacedReservationStillReceivesAtomicPublication)
{
    auto current = manager();
    const auto id = create(*current, staged());
    const auto text = std::format("{:08X}", id);
    const auto directory = root / text;
    std::filesystem::rename(directory, root / "old");
    std::filesystem::create_directory(directory);
    std::filesystem::rename(root / "old/.preserve", directory / ".preserve");
    pump();
    std::ofstream(root / "staging") << "ready";
    std::filesystem::rename(
        root / "staging",
        directory / ("RSCDUMP.SERIAL." + text + ".20261115123456"));
    pump();
    EXPECT_EQ(current->at(id).status(), State::Completed);
}

TEST_F(Entries, RestoreInstallsWatchesAndPreservesReadyMetadata)
{
    uint32_t id{};
    uint64_t start{};
    {
        auto current = manager();
        auto params = staged(false);
        params[eidKey] = uint64_t{77};
        id = create(*current, params);
        start = current->at(id).startTime();
    }
    {
        auto restored = manager();
        artifact(id, false);
        pump();
        ASSERT_EQ(restored->at(id).status(), State::Completed);
    }
    auto restored = manager();
    ASSERT_EQ(restored->at(id).status(), State::Completed);
    EXPECT_EQ(restored->at(id).startTime(), start);
    EXPECT_EQ(dynamic_cast<openpower::dump::Entry&>(restored->at(id)).pelid(),
              77);
}

TEST_F(Entries, InvalidAndAmbiguousFilesDoNotComplete)
{
    auto current = manager();
    const auto id = create(*current, staged());
    auto wrongTag = artifact(id, false);
    pump();
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
    EXPECT_FALSE(storage::parseDumpFile(wrongTag));
    std::filesystem::remove(wrongTag);
    auto impossible = artifact(id, true, "20260230123456");
    EXPECT_FALSE(storage::parseDumpFile(impossible));
    std::filesystem::remove(impossible);
    auto valid = artifact(id);
    auto second = artifact(id, true, "20261115123457");
    EXPECT_THROW(storage::findDumpFile(valid.parent_path()), std::exception);
    pump();
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
    std::filesystem::remove(second);
    std::filesystem::remove(valid);
    std::filesystem::create_symlink("/etc/passwd", valid);
    EXPECT_FALSE(storage::parseDumpFile(valid));
}

TEST_F(Entries, ExternalFailurePersistsAndCannotForgeReadiness)
{
    uint32_t id{};
    {
        auto current = manager();
        id = create(*current, staged(false));
        auto& entry = dynamic_cast<openpower::dump::Entry&>(current->at(id));
        EXPECT_THROW(entry.status(State::Completed), std::exception);
        EXPECT_EQ(entry.status(), State::NotStarted);
        entry.status(State::Failed);
    }
    auto restored = manager();
    EXPECT_EQ(restored->at(id).status(), State::Failed);
    const auto record =
        root / std::format("{:08X}", id) / ".preserve" / OP_SERIAL_FILE;
    std::filesystem::remove(record);
    std::filesystem::create_directory(record);
    EXPECT_THROW(restored->at(id).status(State::Aborted), std::exception);
    EXPECT_EQ(restored->at(id).status(), State::Failed);
}

TEST_F(Entries, RealDbusReadyPropertiesAndFileHandleAgree)
{
    auto current = manager();
    auto params = staged(false);
    params[eidKey] = uint64_t{0x12345678};
    const auto id = create(*current, params);
    artifact(id, false);
    pump();
    ASSERT_EQ(current->at(id).status(), State::Completed);
    const std::string service(bus->get_unique_name());
    const auto object =
        "/xyz/openbmc_project/dump/system/entry/" + std::format("{:08X}", id);
    std::atomic<bool> done{false};
    std::exception_ptr failure;
    std::jthread requester([&] {
        try
        {
            auto client = sdbusplus::bus::new_bus();
            auto get = [&](const char* interface, const char* property) {
                auto method = client.new_method_call(
                    service.c_str(), object.c_str(),
                    "org.freedesktop.DBus.Properties", "Get");
                method.append(interface, property);
                auto reply = client.call(method, 1000000);
                std::variant<uint32_t, uint64_t, bool, std::string> result;
                reply.read(result);
                return result;
            };
            EXPECT_EQ(std::get<uint32_t>(
                          get("org.open_power.Logging.PEL.PELID", "PELID")),
                      0x12345678);
            EXPECT_EQ(std::get<uint64_t>(
                          get("xyz.openbmc_project.Dump.Entry", "Size")),
                      17);
            EXPECT_EQ(
                std::get<std::string>(
                    get("xyz.openbmc_project.Common.Progress", "Status")),
                "xyz.openbmc_project.Common.Progress.OperationStatus.Completed");
            auto method = client.new_method_call(
                service.c_str(), object.c_str(),
                "xyz.openbmc_project.Dump.Entry", "GetFileHandle");
            auto reply = client.call(method, 1000000);
            sdbusplus::message::unix_fd descriptor;
            reply.read(descriptor);
            char bytes[32]{};
            EXPECT_GT(::read(descriptor, bytes, sizeof(bytes)), 0);
            EXPECT_EQ(std::string(bytes), "real dump payload");
        }
        catch (...)
        {
            failure = std::current_exception();
        }
        done = true;
    });
    while (!done)
        EXPECT_GE(sd_event_run(event.get(), 10000), 0);
    requester.join();
    if (failure)
        std::rethrow_exception(failure);
}

TEST_F(Entries, FailedFilesystemDeleteReturnsTypedDbusErrorAndRetainsEntry)
{
    if (::geteuid() == 0)
        GTEST_SKIP()
            << "permission failure is exercised by the non-root validation run";
    auto current = manager();
    const auto id = create(*current, staged());
    const auto file = artifact(id);
    pump();
    auto observer = sdbusplus::bus::new_bus();
    unsigned actions{};
    sdbusplus::bus::match_t match(
        observer,
        "type='signal',interface='xyz.openbmc_project.Dump.Actions',member='Completed'",
        [&](sdbusplus::message_t&) { ++actions; });
    const auto directory = file.parent_path();
    std::filesystem::permissions(directory,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_exec);
    const std::string service(bus->get_unique_name());
    const auto object =
        "/xyz/openbmc_project/dump/system/entry/" + std::format("{:08X}", id);
    std::atomic<bool> done{false};
    std::string response;
    std::jthread requester([&] {
        try
        {
            auto client = sdbusplus::bus::new_bus();
            auto method = client.new_method_call(
                service.c_str(), object.c_str(),
                "xyz.openbmc_project.Object.Delete", "Delete");
            client.call(method, 1000000);
            response = "unexpected-success";
        }
        catch (const sdbusplus::exception::SdBusError& error)
        {
            response = error.name();
        }
        catch (const std::exception& error)
        {
            response = error.what();
        }
        done = true;
    });
    while (!done)
        EXPECT_GE(sd_event_run(event.get(), 10000), 0);
    requester.join();
    std::filesystem::permissions(directory, std::filesystem::perms::owner_all);
    EXPECT_EQ(response, "xyz.openbmc_project.Common.Error.InternalFailure");
    drain(observer);
    EXPECT_EQ(actions, 0);
    EXPECT_EQ(current->count(), 1);
    EXPECT_TRUE(std::filesystem::exists(file));
    EXPECT_TRUE(
        std::filesystem::exists(directory / ".preserve" / OP_SERIAL_FILE));
}

TEST_F(Entries, RealDbusStatusRejectsFalseReadinessAndFailedCommit)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    const std::string service(bus->get_unique_name());
    const auto object =
        "/xyz/openbmc_project/dump/system/entry/" + std::format("{:08X}", id);
    auto set = [&](const char* status) {
        runClient([&](sdbusplus::bus_t& client) {
            auto method = client.new_method_call(
                service.c_str(), object.c_str(),
                "org.freedesktop.DBus.Properties", "Set");
            method.append("xyz.openbmc_project.Common.Progress", "Status",
                          std::variant<std::string>{status});
            client.call(method, 1000000);
        });
    };
    auto unavailable = [&](const char* state) {
        try
        {
            set(state);
            ADD_FAILURE() << "failed property write was acknowledged";
        }
        catch (const sdbusplus::exception::SdBusError& error)
        {
            EXPECT_STREQ(error.name(),
                         "xyz.openbmc_project.Common.Error.Unavailable");
        }
    };
    unavailable(
        "xyz.openbmc_project.Common.Progress.OperationStatus.Completed");
    EXPECT_EQ(current->at(id).status(), State::NotStarted);
    EXPECT_NO_THROW(
        set("xyz.openbmc_project.Common.Progress.OperationStatus.Failed"));
    EXPECT_EQ(current->at(id).status(), State::Failed);
    const auto record =
        root / std::format("{:08X}", id) / ".preserve" / OP_SERIAL_FILE;
    std::filesystem::remove(record);
    std::filesystem::create_directory(record);
    unavailable("xyz.openbmc_project.Common.Progress.OperationStatus.Aborted");
    EXPECT_EQ(current->at(id).status(), State::Failed);
}

TEST_F(Entries, RealDbusRegistrationReturnsDeclaredOperationalError)
{
    auto current = manager();
    const auto allocator = root / ".allocator.json";
    std::filesystem::remove(allocator);
    std::filesystem::create_directory(allocator);
    const std::string service(bus->get_unique_name());
    std::string response;
    runClient([&](sdbusplus::bus_t& client) {
        auto method = client.new_method_call(
            service.c_str(), "/xyz/openbmc_project/dump/system",
            "xyz.openbmc_project.Dump.Create", "CreateDump");
        method.append(staged(false));
        try
        {
            client.call(method, 1000000);
            response = "unexpected-success";
        }
        catch (const sdbusplus::exception::SdBusError& error)
        {
            response = error.name();
        }
    });
    EXPECT_EQ(response, "xyz.openbmc_project.Common.Error.Unavailable");
    EXPECT_EQ(current->count(), 0);
}

TEST_F(Entries, ExternalOffloadAcknowledgementCommitsBeforeItsAction)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    const auto file = artifact(id, false);
    pump();
    const auto record = file.parent_path() / ".preserve" / OP_SERIAL_FILE;
    const auto previous = storage::readJson(record);
    auto observer = sdbusplus::bus::new_bus();
    unsigned actions{};
    sdbusplus::bus::match_t match(
        observer,
        "type='signal',interface='xyz.openbmc_project.Dump.Actions',member='Completed'",
        [&](sdbusplus::message_t&) { ++actions; });
    const std::string service(bus->get_unique_name());
    const auto object =
        "/xyz/openbmc_project/dump/system/entry/" + std::format("{:08X}", id);
    auto acknowledge = [&] {
        runClient([&](sdbusplus::bus_t& client) {
            auto method = client.new_method_call(
                service.c_str(), object.c_str(),
                "org.freedesktop.DBus.Properties", "Set");
            method.append("xyz.openbmc_project.Dump.Entry", "Offloaded",
                          std::variant<bool>{true});
            client.call(method, 1000000);
        });
    };
    std::filesystem::remove(record);
    std::filesystem::create_directory(record);
    try
    {
        acknowledge();
        ADD_FAILURE() << "failed offload acknowledgement returned success";
    }
    catch (const sdbusplus::exception::SdBusError& error)
    {
        EXPECT_STREQ(error.name(),
                     "xyz.openbmc_project.Common.Error.Unavailable");
    }
    EXPECT_FALSE(current->at(id).offloaded());
    drain(observer);
    EXPECT_EQ(actions, 0);
    std::filesystem::remove(record);
    storage::writeJson(record, previous);
    EXPECT_NO_THROW(acknowledge());
    EXPECT_TRUE(current->at(id).offloaded());
    EXPECT_EQ(storage::readJson(record).at("offloaded"), true);
    drain(observer);
    EXPECT_EQ(actions, 1);
    EXPECT_NO_THROW(acknowledge());
    drain(observer);
    EXPECT_EQ(actions, 1);
    current.reset();
    auto restored = manager();
    EXPECT_TRUE(restored->at(id).offloaded());
    drain(observer);
    EXPECT_EQ(actions, 1);
}

TEST_F(Entries, RestoredInterfacesAddedContainsCompleteStateExactlyOnce)
{
    uint32_t id{};
    {
        auto current = manager();
        auto params = staged(false);
        params[eidKey] = uint64_t{99};
        id = create(*current, params);
        artifact(id, false);
        pump();
    }
    auto observer = sdbusplus::bus::new_bus();
    unsigned added{};
    using Property = std::variant<uint32_t, uint64_t, bool, std::string>;
    std::map<std::string, std::map<std::string, Property>> properties;
    sdbusplus::bus::match_t match(
        observer,
        "type='signal',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'",
        [&](sdbusplus::message_t& message) {
            sdbusplus::object_path object;
            std::map<std::string, std::map<std::string, Property>> received;
            message.read(object, received);
            if (std::filesystem::path(object.str).filename() ==
                std::format("{:08X}", id))
            {
                ++added;
                properties = std::move(received);
            }
        });
    auto restored = manager();
    bus->flush();
    for (unsigned i = 0; i < 30; ++i)
    {
        observer.process_discard();
        observer.wait(std::chrono::microseconds(1000));
    }
    EXPECT_EQ(added, 1);
    EXPECT_EQ(
        std::get<std::string>(
            properties.at("xyz.openbmc_project.Common.Progress").at("Status")),
        "xyz.openbmc_project.Common.Progress.OperationStatus.Completed");
    EXPECT_EQ(
        std::get<uint32_t>(
            properties.at("org.open_power.Logging.PEL.PELID").at("PELID")),
        99);
    EXPECT_EQ(std::get<uint64_t>(
                  properties.at("xyz.openbmc_project.Dump.Entry").at("Size")),
              17);
}

TEST_F(Entries, OnlyNewNormalCreationRequestsCollectionAfterPublication)
{
    dump_test::Provider provider(dump_test::Reply::allow);
    auto observer = sdbusplus::bus::new_bus();
    using Property = std::variant<uint32_t, uint64_t, bool, std::string>;
    using Interfaces = std::map<std::string, std::map<std::string, Property>>;
    std::map<std::string, Interfaces> snapshots;
    std::vector<std::string> order;
    std::vector<std::string> requests;
    sdbusplus::bus::match_t added(
        observer,
        "type='signal',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'",
        [&](sdbusplus::message_t& message) {
            sdbusplus::object_path path;
            Interfaces properties;
            message.read(path, properties);
            if (path.str.starts_with("/xyz/openbmc_project/dump/system/entry/"))
            {
                order.push_back("Added");
                snapshots[path.str] = std::move(properties);
            }
        });
    sdbusplus::bus::match_t requested(
        observer,
        "type='signal',interface='org.open_power.Dump.Collection',member='Requested',path='/xyz/openbmc_project/dump/system'",
        [&](sdbusplus::message_t& message) {
            sdbusplus::object_path entry;
            message.read(entry);
            order.push_back("Requested");
            requests.push_back(entry.str);
            // The entry must already be announced with its original request
            // properties and durable reservation when consumers see this event.
            EXPECT_TRUE(snapshots.contains(entry.str));
            const auto& properties = snapshots.at(entry.str);
            const auto start = std::get<uint64_t>(
                properties.at("xyz.openbmc_project.Common.Progress")
                    .at("StartTime"));
            EXPECT_GT(start, 0);
            EXPECT_EQ(
                std::get<std::string>(
                    properties.at("xyz.openbmc_project.Common.Progress")
                        .at("Status")),
                "xyz.openbmc_project.Common.Progress.OperationStatus.InProgress");
            EXPECT_EQ(std::get<uint32_t>(
                          properties.at("org.open_power.Logging.PEL.PELID")
                              .at("PELID")),
                      42);
            const auto record = storage::readJson(
                root / std::filesystem::path(entry.str).filename() /
                ".preserve" / OP_SERIAL_FILE);
            EXPECT_EQ(record.at("startTime"), start);
            EXPECT_EQ(
                record.at("status"),
                "xyz.openbmc_project.Common.Progress.OperationStatus.InProgress");
            EXPECT_EQ(record.at("fileName"), "");
        });
    auto current = manager();
    phosphor::dump::DumpCreateParams params{{typeKey, std::string(systemType)},
                                            {eidKey, uint64_t{42}}};
    const auto id = create(*current, params);
    const auto object =
        "/xyz/openbmc_project/dump/system/entry/" + std::format("{:08X}", id);
    const auto start = current->at(id).startTime();
    bus->flush();
    drain(observer);
    EXPECT_EQ(order, (std::vector<std::string>{"Added", "Requested"}));
    EXPECT_EQ(requests, std::vector<std::string>{object});
    EXPECT_EQ(provider.requests(), std::vector<std::string>{systemType});
    current.reset();
    order.clear();
    snapshots.clear();
    requests.clear();
    auto restored = manager();
    bus->flush();
    drain(observer);
    EXPECT_EQ(order, std::vector<std::string>{"Added"});
    EXPECT_TRUE(requests.empty());
    EXPECT_EQ(restored->at(id).status(), State::InProgress);
    EXPECT_EQ(restored->at(id).startTime(), start);
    // Writable progress does not constitute a new collection request.
    restored->at(id).status(State::Failed);
    restored->at(id).status(State::InProgress);
    artifact(id, false);
    pump();
    bus->flush();
    drain(observer);
    EXPECT_EQ(restored->at(id).status(), State::Completed);
    EXPECT_TRUE(requests.empty());
    EXPECT_TRUE(provider.requests().empty());
}

TEST_F(Entries, StagedRegistrationsAndTheirLifecycleNeverRequestCollection)
{
    auto observer = sdbusplus::bus::new_bus();
    unsigned requests{};
    sdbusplus::bus::match_t requested(
        observer,
        "type='signal',interface='org.open_power.Dump.Collection',member='Requested',path='/xyz/openbmc_project/dump/system'",
        [&](sdbusplus::message_t&) { ++requests; });
    uint32_t system{};
    uint32_t resource{};
    {
        auto current = manager();
        system = create(*current, staged(false));
        resource = create(*current, staged());
        bus->flush();
        drain(observer);
        EXPECT_EQ(requests, 0);
    }
    auto restored = manager();
    restored->at(system).status(State::InProgress);
    restored->at(system).status(State::Failed);
    restored->at(system).status(State::InProgress);
    artifact(system, false);
    artifact(resource, true);
    pump();
    ASSERT_EQ(restored->at(system).status(), State::Completed);
    ASSERT_EQ(restored->at(resource).status(), State::Completed);
    restored->at(system).offloaded(true);
    bus->flush();
    drain(observer);
    EXPECT_EQ(requests, 0);
}

TEST_F(Entries, FailedNewReservationDoesNotPublishACollectionRequest)
{
    dump_test::Provider provider(dump_test::Reply::allow);
    auto observer = sdbusplus::bus::new_bus();
    unsigned requests{};
    sdbusplus::bus::match_t requested(
        observer,
        "type='signal',interface='org.open_power.Dump.Collection',member='Requested'",
        [&](sdbusplus::message_t&) { ++requests; });
    auto current = manager();
    const auto allocator = root / ".allocator.json";
    std::filesystem::remove(allocator);
    std::filesystem::create_directory(allocator);
    phosphor::dump::DumpCreateParams params{{typeKey, std::string(systemType)}};
    EXPECT_THROW(current->createDump(params), std::exception);
    bus->flush();
    drain(observer);
    EXPECT_EQ(current->count(), 0);
    EXPECT_EQ(requests, 0);
}

TEST_F(Entries, CollectionRequestInterfaceIsActuallyIntrospectable)
{
    auto current = manager();
    const std::string service(bus->get_unique_name());
    std::string xml;
    runClient([&](sdbusplus::bus_t& client) {
        auto method = client.new_method_call(
            service.c_str(), "/xyz/openbmc_project/dump/system",
            "org.freedesktop.DBus.Introspectable", "Introspect");
        auto reply = client.call(method, 1000000);
        reply.read(xml);
    });
    const auto begin =
        xml.find("<interface name=\"org.open_power.Dump.Collection\">");
    ASSERT_NE(begin, std::string::npos);
    const auto end = xml.find("</interface>", begin);
    ASSERT_NE(end, std::string::npos);
    const auto collection = xml.substr(begin, end - begin);
    EXPECT_NE(collection.find("<signal name=\"Requested\">"),
              std::string::npos);
    EXPECT_NE(collection.find("type=\"o\""), std::string::npos);
}

TEST_F(Entries, NewAndRestoredEntriesPublishBeforeAnyPropertyChanges)
{
    auto observer = sdbusplus::bus::new_bus();
    using Property = std::variant<uint32_t, uint64_t, bool, std::string>;
    std::map<std::string, unsigned> announced;
    std::map<std::string, std::string> lastChange;
    unsigned earlyChanges{};
    unsigned changes{};
    sdbusplus::bus::match_t added(
        observer,
        "type='signal',interface='org.freedesktop.DBus.ObjectManager',member='InterfacesAdded'",
        [&](sdbusplus::message_t& message) {
            sdbusplus::object_path path;
            message.read(path);
            if (path.str.starts_with("/xyz/openbmc_project/dump/system/entry/"))
                ++announced[path.str];
        });
    sdbusplus::bus::match_t changed(
        observer,
        "type='signal',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path_namespace='/xyz/openbmc_project/dump/system/entry'",
        [&](sdbusplus::message_t& message) {
            const std::string path(message.get_path());
            if (!announced.contains(path))
                ++earlyChanges;
            ++changes;
            std::string interface;
            std::map<std::string, Property> properties;
            std::vector<std::string> invalidated;
            message.read(interface, properties, invalidated);
            const auto status = properties.find("Status");
            lastChange[path] =
                status != properties.end() &&
                        std::get<std::string>(status->second) ==
                            "xyz.openbmc_project.Common.Progress.OperationStatus.Completed"
                    ? "Completed"
                    : "Other";
        });
    auto current = manager();
    auto systemParams = staged(false);
    systemParams[eidKey] = uint64_t{123};
    systemParams
        ["xyz.openbmc_project.Dump.Create.CreateParameters.OriginatorId"] =
            std::string("new-originator");
    const auto system = create(*current, systemParams);
    auto resourceParams = staged();
    resourceParams["com.ibm.Dump.Create.CreateParameters.VSPString"] =
        std::string("processor");
    resourceParams["com.ibm.Dump.Create.CreateParameters.Password"] =
        std::string("challenge");
    resourceParams["com.ibm.Dump.Create.CreateParameters.ACFPath"] =
        std::string("/tmp/acf");
    const auto resource = create(*current, resourceParams);
    bus->flush();
    drain(observer);
    EXPECT_EQ(earlyChanges, 0);
    EXPECT_EQ(changes, 0);
    ASSERT_EQ(announced.size(), 2);
    for (const auto& [path, count] : announced)
        EXPECT_EQ(count, 1) << path;
    artifact(system, false);
    artifact(resource, true);
    pump();
    bus->flush();
    drain(observer);
    EXPECT_EQ(earlyChanges, 0);
    EXPECT_GT(changes, 0);
    for (const auto& [path, last] : lastChange)
        EXPECT_EQ(last, "Completed") << path;
    current.reset();

    // Include the generic legacy metadata path, not only the new reservation.
    const uint32_t legacy = 0xA0000011;
    std::filesystem::create_directory(root / "A0000011");
    artifact(legacy, false);
    storage::writeJson(
        root / "A0000011/.preserve/serialized_entry.json",
        {{"version", 1},
         {"dumpId", legacy},
         {"originatorId", "legacy-originator"},
         {"originatorType", phosphor::dump::originatorTypes::Internal},
         {"startTime", uint64_t{42}}});
    storage::writeJson(root / "A0000011/.preserve/openpower_entry.json",
                       {{"version", 1},
                        {"dumpId", legacy},
                        {"pelid", 77},
                        {"systemImpact", 1},
                        {"userChallenge", "legacy"}});
    announced.clear();
    lastChange.clear();
    earlyChanges = 0;
    changes = 0;
    auto restored = manager();
    bus->flush();
    drain(observer);
    EXPECT_EQ(earlyChanges, 0);
    EXPECT_EQ(changes, 0);
    ASSERT_EQ(announced.size(), 3);
    for (const auto& [path, count] : announced)
        EXPECT_EQ(count, 1) << path;
    EXPECT_EQ(restored->at(legacy).startTime(), 42);
}

TEST_F(Entries, LegacyMetadataAndArtifactsUpgradeWithoutLosingAssociation)
{
    const uint32_t id = 0xA0000007;
    std::filesystem::create_directory(root / "A0000007");
    artifact(id, false);
    storage::writeJson(root / "A0000007/.preserve/openpower_entry.json",
                       {{"version", 1},
                        {"dumpId", id},
                        {"pelid", 123},
                        {"systemImpact", 0},
                        {"userChallenge", "legacy"}});
    auto restored = manager();
    ASSERT_EQ(restored->count(), 1);
    auto& entry = dynamic_cast<system::Entry&>(restored->at(id));
    EXPECT_EQ(entry.pelid(), 123);
    EXPECT_EQ(entry.userChallenge(), "legacy");
    EXPECT_EQ(entry.status(), State::Completed);
    EXPECT_EQ(
        storage::readJson(root / "A0000007/.preserve/openpower_entry.json")
            .at("version"),
        2);
}

TEST_F(Entries, CorruptPendingMetadataDoesNotReuseItsIdentity)
{
    uint32_t id{};
    {
        auto current = manager();
        id = create(*current, staged());
    }
    const auto record =
        root / std::format("{:08X}", id) / ".preserve" / OP_SERIAL_FILE;
    std::ofstream(record) << "truncated";
    auto restored = manager();
    EXPECT_EQ(restored->count(), 0);
    EXPECT_GT(create(*restored, staged()) & DUMP_ID_VALUE_MASK,
              id & DUMP_ID_VALUE_MASK);
    EXPECT_TRUE(std::filesystem::exists(record));
}

TEST_F(Entries, ExhaustedOrOversizedAllocatorCannotWrapIdentifiers)
{
    storage::writeHighWater(root, DUMP_ID_VALUE_MASK);
    {
        auto current = manager();
        EXPECT_THROW(current->createDump(staged()), std::exception);
    }
    storage::writeJson(
        root / ".allocator.json",
        {{"version", 1}, {"lastEntryId", uint64_t{0x100000001}}});
    EXPECT_THROW(storage::readHighWater(root), std::exception);
    auto current = manager();
    EXPECT_THROW(current->createDump(staged()), std::exception);
}

TEST_F(Entries, CorruptMetadataPreservesDiskAndCannotPoisonHealthyObjects)
{
    using Json = nlohmann::json;
    using Property = std::variant<uint32_t, uint64_t, bool, std::string>;
    using Interfaces = std::map<std::string, std::map<std::string, Property>>;
    using Objects = std::map<sdbusplus::object_path, Interfaces>;
    auto bytes = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    uint32_t healthy{};
    Json prototype;
    {
        auto current = manager();
        auto params = staged(false);
        params[eidKey] = uint64_t{99};
        healthy = create(*current, params);
        prototype = storage::readJson(root / std::format("{:08X}", healthy) /
                                      ".preserve" / OP_SERIAL_FILE);
    }
    struct Corruption
    {
        bool legacy;
        bool topLevel;
        std::string field;
        Json value;
        uint32_t prefix;
    };
    std::vector<Corruption> corruptions;
    const std::vector<Json> invalidIds{Json(-1), Json(1.25),
                                       Json(uint64_t{0x100000000})};
    for (const bool legacy : {false, true})
    {
        for (const auto& invalid : invalidIds)
        {
            corruptions.push_back(
                {legacy, false, "errorLogId", invalid, SBE_DUMP_ID_PREFIX});
            corruptions.push_back(
                {legacy, false, "failingUnitId", invalid, SBE_DUMP_ID_PREFIX});
            corruptions.push_back(
                {legacy, true, "pelid", invalid, SYSTEM_DUMP_ID_PREFIX});
        }
        corruptions.push_back(
            {legacy, false, "systemImpact", Json(2), SYSTEM_DUMP_ID_PREFIX});
    }
    for (const auto& invalid : invalidIds)
        corruptions.push_back(
            {false, false, "systemImpact", invalid, SYSTEM_DUMP_ID_PREFIX});
    corruptions.push_back(
        {false, false, "sbeTrigger", "invalid-trigger", SBE_DUMP_ID_PREFIX});
    std::map<std::filesystem::path, std::string> originals;
    uint32_t counter = 100;
    for (const auto& corruption : corruptions)
    {
        const auto id = corruption.prefix | ++counter;
        const auto directory = root / std::format("{:08X}", id);
        Json record;
        if (corruption.legacy)
            record = {{"version", 1}, {"dumpId", id}, {"pelid", 7}};
        else
        {
            record = prototype;
            record["dumpId"] = id;
            record["status"] =
                "xyz.openbmc_project.Common.Progress.OperationStatus.InProgress";
            record["metadata"] = Json::object();
        }
        auto& metadata = corruption.legacy ? record : record["metadata"];
        if (corruption.prefix == SBE_DUMP_ID_PREFIX)
        {
            metadata["errorLogId"] = 7;
            metadata["failingUnitId"] = 8;
        }
        if (corruption.topLevel)
            record[corruption.field] = corruption.value;
        else
            metadata[corruption.field] = corruption.value;
        const auto path = directory / ".preserve" / OP_SERIAL_FILE;
        storage::writeJson(path, record);
        originals[path] = bytes(path);
        if (corruption.legacy)
        {
            const auto file = artifact(id, false);
            originals[file] = bytes(file);
        }
    }
    // Reject a legacy common ID mismatch without the generic deserializer's
    // destructive cleanup of the entire metadata directory.
    const auto legacy = SYSTEM_DUMP_ID_PREFIX | ++counter;
    const auto legacyDirectory = root / std::format("{:08X}", legacy);
    storage::writeJson(legacyDirectory / ".preserve" / OP_SERIAL_FILE,
                       {{"version", 1},
                        {"dumpId", legacy},
                        {"pelid", 7},
                        {"systemImpact", 0}});
    const auto common =
        legacyDirectory / ".preserve" / phosphor::dump::SERIAL_FILE;
    storage::writeJson(
        common, {{"version", 1},
                 {"dumpId", legacy + 1},
                 {"originatorId", "retained"},
                 {"originatorType", phosphor::dump::originatorTypes::Internal},
                 {"startTime", 42}});
    const auto legacyFile = artifact(legacy, false);
    originals[common] = bytes(common);
    originals[legacyFile] = bytes(legacyFile);
    originals[legacyDirectory / ".preserve" / OP_SERIAL_FILE] =
        bytes(legacyDirectory / ".preserve" / OP_SERIAL_FILE);

    auto restored = manager();
    ASSERT_EQ(restored->count(), 1);
    EXPECT_EQ(restored->at(healthy).status(), State::NotStarted);
    for (const auto& [path, original] : originals)
    {
        EXPECT_TRUE(std::filesystem::exists(path)) << path;
        EXPECT_EQ(bytes(path), original) << path;
    }
    const std::string service(bus->get_unique_name());
    Objects objects;
    runClient([&](sdbusplus::bus_t& client) {
        auto method = client.new_method_call(
            service.c_str(), "/xyz/openbmc_project/dump",
            "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
        auto reply = client.call(method, 1000000);
        reply.read(objects);
    });
    const auto healthyPath = "/xyz/openbmc_project/dump/system/entry/" +
                             std::format("{:08X}", healthy);
    ASSERT_TRUE(objects.contains(sdbusplus::object_path(healthyPath)));
    EXPECT_EQ(std::get<uint32_t>(objects.at(sdbusplus::object_path(healthyPath))
                                     .at("org.open_power.Logging.PEL.PELID")
                                     .at("PELID")),
              99);
    unsigned entryCount{};
    for (const auto& [path, interfaces] : objects)
    {
        static_cast<void>(interfaces);
        if (path.str.starts_with("/xyz/openbmc_project/dump/system/entry/"))
            ++entryCount;
    }
    EXPECT_EQ(entryCount, 1);

    dump_test::Provider provider(dump_test::Reply::allow);
    auto observer = sdbusplus::bus::new_bus();
    std::vector<std::string> requests;
    sdbusplus::bus::match_t requested(
        observer,
        "type='signal',interface='org.open_power.Dump.Collection',member='Requested'",
        [&](sdbusplus::message_t& message) {
            sdbusplus::object_path entry;
            message.read(entry);
            requests.push_back(entry.str);
        });
    const auto fresh = create(*restored, {{typeKey, std::string(systemType)},
                                          {eidKey, uint64_t{77}}});
    const auto freshPath = "/xyz/openbmc_project/dump/system/entry/" +
                           std::format("{:08X}", fresh);
    bus->flush();
    drain(observer);
    EXPECT_EQ(requests, std::vector<std::string>{freshPath});
    std::map<std::string, Property> progress;
    runClient([&](sdbusplus::bus_t& client) {
        auto method =
            client.new_method_call(service.c_str(), freshPath.c_str(),
                                   "org.freedesktop.DBus.Properties", "GetAll");
        method.append("xyz.openbmc_project.Common.Progress");
        auto reply = client.call(method, 1000000);
        reply.read(progress);
    });
    EXPECT_EQ(std::get<std::string>(progress.at("Status")),
              "xyz.openbmc_project.Common.Progress.OperationStatus.InProgress");
    EXPECT_GT(std::get<uint64_t>(progress.at("StartTime")), 0);
}

TEST_F(Entries, CorruptAllocatorRefusesNewIdentity)
{
    storage::writeJson(root / ".allocator.json",
                       {{"version", 99}, {"lastEntryId", 1}});
    auto current = manager();
    EXPECT_THROW(current->createDump(staged()), std::exception);
}
} // namespace

TEST_F(Entries, UncertainStatusCanBeConfirmedByAnIdempotentRetry)
{
    auto current = manager();
    const auto id = create(*current, staged());
    dump_test::failDirectorySyncAfter();
    EXPECT_THROW(current->at(id).status(State::Failed),
                 sdbusplus::exception::SdBusError);
    EXPECT_EQ(current->at(id).status(), State::Failed);
    const auto record =
        root / std::format("{:08X}", id) / ".preserve" / OP_SERIAL_FILE;
    EXPECT_EQ(storage::readJson(record).at("status"),
              "xyz.openbmc_project.Common.Progress.OperationStatus.Failed");
    EXPECT_NO_THROW(current->at(id).status(State::Failed));
}

TEST_F(Entries, UncertainAllocatorReplacementDoesNotReuseTheIdentity)
{
    auto current = manager();
    dump_test::failDirectorySyncAfter();
    EXPECT_THROW(create(*current, staged()),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
    EXPECT_EQ(current->count(), 0);
    EXPECT_EQ(storage::readHighWater(root), 1);
    EXPECT_EQ(create(*current, staged()) & DUMP_ID_VALUE_MASK, 2);
}

TEST_F(Entries, ProspectiveCompletionNeedsSuccessfulSyncBeforeReadiness)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    const auto file = artifact(id, false);
    const auto details = storage::parseDumpFile(file);
    ASSERT_TRUE(details);
    auto& local = dynamic_cast<openpower::dump::Entry&>(current->at(id));
    dump_test::failDirectorySyncAfter(1);
    EXPECT_THROW(local.update(details->timestamp, details->size, file),
                 phosphor::dump::MetadataDurabilityError);
    EXPECT_NE(current->at(id).status(), State::Completed);
    current.reset();
    // Even a visible prospective Completed record is not public readiness if
    // its storage cannot currently be synchronized on recovery.
    dump_test::failDirectorySyncAfter(0, 20);
    auto unavailable = manager();
    EXPECT_EQ(unavailable->count(), 0);
    unavailable.reset();
    dump_test::clearSyncFault();
    auto recovered = manager();
    ASSERT_EQ(recovered->count(), 1);
    EXPECT_EQ(recovered->at(id).status(), State::Completed);
}

TEST_F(Entries, FailedInitialRecordRemovesOnlyItsOwnedEmptyShell)
{
    auto current = manager();
    dump_test::failFileSyncAfter(1);
    EXPECT_THROW(create(*current, staged()),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
    EXPECT_EQ(current->count(), 0);
    EXPECT_FALSE(std::filesystem::exists(root / "B0000001"));
    EXPECT_EQ(storage::readHighWater(root), 1);
    EXPECT_EQ(create(*current, staged()) & DUMP_ID_VALUE_MASK, 2);
}

TEST_F(Entries, UncertainOffloadIsVisibleButNotAcknowledgedUntilRetry)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    const auto file = artifact(id, false);
    pump();
    const auto record = file.parent_path() / ".preserve" / OP_SERIAL_FILE;
    auto observer = sdbusplus::bus::new_bus();
    unsigned actions{};
    sdbusplus::bus::match_t match(
        observer,
        "type='signal',interface='xyz.openbmc_project.Dump.Actions',member='Completed'",
        [&](sdbusplus::message_t&) { ++actions; });
    dump_test::failDirectorySyncAfter();
    EXPECT_THROW(current->at(id).offloaded(true),
                 sdbusplus::exception::SdBusError);
    EXPECT_TRUE(current->at(id).offloaded());
    EXPECT_EQ(storage::readJson(record).at("offloaded"), true);
    drain(observer);
    EXPECT_EQ(actions, 0);
    EXPECT_NO_THROW(current->at(id).offloaded(true));
    drain(observer);
    EXPECT_EQ(actions, 1);
    EXPECT_NO_THROW(current->at(id).offloaded(true));
    drain(observer);
    EXPECT_EQ(actions, 1);
}

TEST_F(Entries, UncertainOffloadUriRetryUsesOneMetadataTransaction)
{
    auto current = manager();
    const auto id = create(*current, staged(false));
    const auto file = artifact(id, false);
    pump();
    const auto record = file.parent_path() / ".preserve" / OP_SERIAL_FILE;
    auto transfer = [&](const std::string& uri) {
        std::atomic<bool> received{false};
        std::jthread receiver([&] {
            for (unsigned attempt = 0; attempt < 500; ++attempt)
            {
                const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
                if (fd < 0)
                    return;
                sockaddr_un address{};
                address.sun_family = AF_UNIX;
                std::strncpy(address.sun_path, uri.c_str(),
                             sizeof(address.sun_path) - 1);
                if (::connect(fd, reinterpret_cast<sockaddr*>(&address),
                              sizeof(address)) == 0)
                {
                    char buffer[128]{};
                    const auto count = ::read(fd, buffer, sizeof(buffer));
                    received = count == 17 &&
                               std::string(buffer, 17) == "real dump payload";
                    ::close(fd);
                    return;
                }
                ::close(fd);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        std::exception_ptr failure;
        try
        {
            current->at(id).initiateOffload(uri);
        }
        catch (...)
        {
            failure = std::current_exception();
        }
        receiver.join();
        EXPECT_TRUE(received);
        if (failure)
            std::rethrow_exception(failure);
    };
    const auto first = (root / "first.sock").string();
    dump_test::failDirectorySyncAfter();
    EXPECT_THROW(transfer(first),
                 sdbusplus::xyz::openbmc_project::Common::Error::Unavailable);
    EXPECT_EQ(current->at(id).offloadUri(), first);
    EXPECT_EQ(storage::readJson(record).at("offloadUri"), first);
    const auto second = (root / "second.sock").string();
    // A second write would now fail before replacement. The URI and true
    // acknowledgement must instead be committed by one prospective write.
    dump_test::failFileSyncAfter(1);
    EXPECT_NO_THROW(transfer(second));
    dump_test::clearSyncFault();
    EXPECT_EQ(current->at(id).offloadUri(), second);
    EXPECT_EQ(storage::readJson(record).at("offloadUri"), second);
    EXPECT_TRUE(current->at(id).offloaded());
}
