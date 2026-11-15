#include "dump_metadata.hpp"
#include "fsync_fault.hpp"

#include <unistd.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

#include <gtest/gtest.h>

namespace phosphor::dump
{
namespace
{

class MetadataTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        auto pattern =
            (std::filesystem::temp_directory_path() / "pdc-metadata-XXXXXX")
                .string();
        auto* result = mkdtemp(pattern.data());
        ASSERT_NE(result, nullptr);
        directory = result;
    }

    void TearDown() override
    {
        dump_test::clearSyncFault();
        std::filesystem::permissions(directory,
                                     std::filesystem::perms::owner_all);
        std::filesystem::remove_all(directory);
    }

    static nlohmann::json read(const std::filesystem::path& path)
    {
        std::ifstream stream(path);
        return nlohmann::json::parse(stream);
    }

    std::filesystem::path directory;
};

TEST_F(MetadataTest, CreatesNestedMetadataAndPreservesValues)
{
    const auto path = directory / "entry" / ".preserve" / "metadata.json";
    const nlohmann::json expected = {
        {"id", 17}, {"value", "line one\nnext=value"}, {"status", "Completed"}};
    writeJsonAtomically(path, expected);
    EXPECT_EQ(read(path), expected);
}

TEST_F(MetadataTest, ReplacesCommittedRecordWithoutTemporaryResidue)
{
    const auto path = directory / "metadata.json";
    writeJsonAtomically(path, {{"sequence", 1}});
    writeJsonAtomically(path, {{"sequence", 2}});
    EXPECT_EQ(read(path).at("sequence"), 2);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory),
                            std::filesystem::directory_iterator()),
              1);
}

TEST_F(MetadataTest, FailedReplacementRetainsCommittedRecord)
{
    if (geteuid() == 0)
    {
        GTEST_SKIP() << "Permission failure requires an unprivileged user";
    }
    const auto path = directory / "metadata.json";
    writeJsonAtomically(path, {{"sequence", 1}});
    std::filesystem::permissions(directory,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_exec);
    EXPECT_THROW(writeJsonAtomically(path, {{"sequence", 2}}),
                 std::system_error);
    std::filesystem::permissions(directory, std::filesystem::perms::owner_all);
    EXPECT_EQ(read(path).at("sequence"), 1);
}

TEST_F(MetadataTest, FailedRenameRemovesOnlyItsTemporaryFile)
{
    const auto path = directory / "metadata.json";
    std::filesystem::create_directory(path);
    EXPECT_THROW(writeJsonAtomically(path, {{"sequence", 1}}),
                 std::filesystem::filesystem_error);
    EXPECT_TRUE(std::filesystem::is_directory(path));
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory),
                            std::filesystem::directory_iterator()),
              1);
}

TEST_F(MetadataTest, FileSyncFailureDoesNotReplaceCommittedRecord)
{
    const auto path = directory / "metadata.json";
    writeJsonAtomically(path, {{"offloaded", false}});
    dump_test::failFileSync();
    EXPECT_THROW(writeJsonAtomically(path, {{"offloaded", true}}),
                 std::system_error);
    EXPECT_EQ(read(path).at("offloaded"), false);
}

TEST_F(MetadataTest, DirectorySyncFailureIdentifiesVisibleReplacement)
{
    const auto path = directory / "metadata.json";
    writeJsonAtomically(path, {{"offloaded", false}});
    dump_test::failDirectorySyncAfter();
    EXPECT_THROW(writeJsonAtomically(path, {{"offloaded", true}}),
                 MetadataDurabilityError);
    EXPECT_EQ(read(path).at("offloaded"), true);
    // An idempotent retry can establish durability without losing its value.
    EXPECT_NO_THROW(writeJsonAtomically(path, {{"offloaded", true}}));
}

} // namespace
} // namespace phosphor::dump
