#include "bmc_dump_entry.hpp"
#include "dump_manager.hpp"
#include "fsync_fault.hpp"

#include <nlohmann/json.hpp>
#include <sdbusplus/server/manager.hpp>

#include <fstream>

#include <gtest/gtest.h>
namespace
{
class Parent : public phosphor::dump::Manager
{
  public:
    using Manager::Manager;
    void restore() override {}
};
TEST(BmcRecovery, CompletionWaitsForMetadataSynchronizationAfterRestart)
{
    auto bus = sdbusplus::bus::new_bus();
    sdbusplus::server::manager_t objects(bus, "/xyz/openbmc_project/dump");
    Parent parent(bus, "/xyz/openbmc_project/dump/bmc",
                  "/xyz/openbmc_project/dump/bmc/entry");
    char pattern[] = "/tmp/pdc-bmc-recovery-XXXXXX";
    const auto root = std::filesystem::path(mkdtemp(pattern));
    ASSERT_FALSE(root.empty());
    const auto file = root / "obmcdump_1_1760000000.bin";
    std::ofstream(file) << "complete payload";
    std::filesystem::create_directory(root / ".preserve");
    dump_test::failDirectorySyncAfter(0, 10);
    auto failed = phosphor::dump::bmc::Entry::deserializeEntry(
        bus, 1, "/xyz/openbmc_project/dump/bmc/entry/1", file, parent);
    ASSERT_NE(failed, nullptr);
    EXPECT_EQ(failed->status(), phosphor::dump::OperationStatus::Failed);
    EXPECT_TRUE(std::filesystem::exists(file));
    failed.reset();
    dump_test::clearSyncFault();
    auto recovered = phosphor::dump::bmc::Entry::deserializeEntry(
        bus, 1, "/xyz/openbmc_project/dump/bmc/entry/1", file, parent);
    ASSERT_NE(recovered, nullptr);
    EXPECT_EQ(recovered->status(), phosphor::dump::OperationStatus::Completed);
    EXPECT_EQ(recovered->size(), std::filesystem::file_size(file));
    recovered.reset();
    std::filesystem::remove_all(root);
}
} // namespace

TEST(BmcRecovery, InvalidOrNewerMetadataIsNotReplacedByRecovery)
{
    auto bus = sdbusplus::bus::new_bus();
    sdbusplus::server::manager_t objects(bus, "/xyz/openbmc_project/dump");
    Parent parent(bus, "/xyz/openbmc_project/dump/bmc",
                  "/xyz/openbmc_project/dump/bmc/entry");
    char pattern[] = "/tmp/pdc-bmc-invalid-XXXXXX";
    const auto root = std::filesystem::path(mkdtemp(pattern));
    const auto file = root / "obmcdump_1_1760000000.bin";
    std::ofstream(file) << "complete payload";
    std::filesystem::create_directory(root / ".preserve");
    const auto record = root / ".preserve" / phosphor::dump::SERIAL_FILE;
    nlohmann::json valid{
        {"version", 1},        {"dumpId", 1},     {"originatorId", "original"},
        {"originatorType", 0}, {"startTime", 42}, {"offloaded", false}};
    for (unsigned test = 0; test < 4; ++test)
    {
        auto value = valid;
        if (test == 0)
            value["version"] = 99;
        if (test == 1)
            value["originatorType"] = "invalid enum";
        if (test == 2)
            value["dumpId"] = 2;
        if (test == 3)
            value["startTime"] = -1;
        const auto bytes = value.dump();
        std::ofstream(record) << bytes;
        auto entry = phosphor::dump::bmc::Entry::deserializeEntry(
            bus, 1, "/xyz/openbmc_project/dump/bmc/entry/1", file, parent);
        ASSERT_NE(entry, nullptr);
        EXPECT_EQ(entry->status(), phosphor::dump::OperationStatus::Failed);
        EXPECT_TRUE(entry->originatorId().empty());
        EXPECT_THROW(entry->offloaded(true), sdbusplus::exception::SdBusError);
        EXPECT_FALSE(entry->offloaded());
        std::ifstream stream(record);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(stream), {}),
                  bytes);
    }
    std::filesystem::remove_all(root);
}
