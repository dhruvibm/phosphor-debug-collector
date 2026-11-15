#include "dump_manager_bmc.hpp"

#include <unistd.h>

#include <sdbusplus/server/manager.hpp>

#include <fstream>

#include <gtest/gtest.h>

namespace
{
class TestManager : public phosphor::dump::bmc::Manager
{
  public:
    TestManager(sdbusplus::bus_t& bus, const phosphor::dump::EventPtr& event,
                const std::filesystem::path& directory) :
        phosphor::dump::bmc::CreateIface(bus, "/xyz/openbmc_project/dump/bmc"),
        phosphor::dump::Manager(bus, "/xyz/openbmc_project/dump/bmc",
                                "/xyz/openbmc_project/dump/bmc/entry"),
        Manager(bus, event, "/xyz/openbmc_project/dump/bmc",
                "/xyz/openbmc_project/dump/bmc/entry", directory.c_str())
    {}
    size_t count() const
    {
        return entries.size();
    }
    auto state(uint32_t id) const
    {
        return entries.at(id)->status();
    }
};

class BmcWatch : public testing::Test
{
  protected:
    void SetUp() override
    {
        char directory[] = "/tmp/pdc-bmc-watch-XXXXXX";
        const auto* created = mkdtemp(directory);
        ASSERT_NE(created, nullptr);
        root = created;
        bus = std::make_unique<sdbusplus::bus_t>(sdbusplus::bus::new_default());
        sd_event* value{};
        ASSERT_GE(sd_event_default(&value), 0);
        event.reset(value);
        objects = std::make_unique<sdbusplus::server::manager_t>(
            *bus, "/xyz/openbmc_project/dump");
    }
    void TearDown() override
    {
        objects.reset();
        bus.reset();
        event.reset();
        std::filesystem::remove_all(root);
    }
    std::filesystem::path root;
    std::unique_ptr<sdbusplus::bus_t> bus;
    phosphor::dump::EventPtr event;
    std::unique_ptr<sdbusplus::server::manager_t> objects;
};

TEST_F(BmcWatch, CoalescedCreateAndCloseCompletesTheArtifact)
{
    TestManager manager(*bus, event, root);
    const auto directory = root / "7";
    std::filesystem::create_directory(directory);
    const auto artifact = directory / "obmcdump_7_1700000000.tar.xz";
    std::ofstream(artifact) << "complete artifact";

    manager.watchCallback({{artifact, IN_CREATE | IN_CLOSE_WRITE}});

    ASSERT_EQ(manager.count(), 1);
    EXPECT_EQ(manager.state(7), phosphor::dump::OperationStatus::Completed);
}

TEST_F(BmcWatch, CoalescedTemporaryFileIsNotAnArtifact)
{
    TestManager manager(*bus, event, root);
    const auto temporary = root / ".dreport.temporary";
    std::ofstream(temporary) << "partial";

    manager.watchCallback({{temporary, IN_CREATE | IN_CLOSE_WRITE}});

    EXPECT_EQ(manager.count(), 0);
}
} // namespace
