#include "watch.hpp"

#include <cstring>
#include <vector>

#include <gtest/gtest.h>

namespace
{
std::vector<char> event(uint32_t mask, std::string name = {})
{
    inotify_event header{};
    header.mask = mask;
    header.len = name.empty() ? 0 : name.size() + 1;
    std::vector<char> bytes(sizeof(header) + header.len);
    std::memcpy(bytes.data(), &header, sizeof(header));
    if (!name.empty())
        std::memcpy(bytes.data() + sizeof(header), name.c_str(), header.len);
    return bytes;
}
TEST(WatchEvents, NamelessOverflowIsForwardedWithoutReadingAName)
{
    const auto bytes = event(IN_Q_OVERFLOW);
    const auto result = phosphor::dump::inotify::decodeEvents(
        "/tmp/dumps", bytes, IN_CLOSE_WRITE);
    ASSERT_EQ(result.size(), 1);
    EXPECT_EQ(result.at("/tmp/dumps"), IN_Q_OVERFLOW);
}
TEST(WatchEvents, CoalescedEventsPreserveEverySelectedMask)
{
    auto bytes = event(IN_CREATE, "file");
    const auto close = event(IN_CLOSE_WRITE, "file");
    bytes.insert(bytes.end(), close.begin(), close.end());
    const auto result = phosphor::dump::inotify::decodeEvents(
        "/tmp/dumps", bytes, IN_CREATE | IN_CLOSE_WRITE);
    EXPECT_EQ(result.at("/tmp/dumps/file"), IN_CREATE | IN_CLOSE_WRITE);
}
TEST(WatchEvents, TruncatedOrUnterminatedInputIsRejected)
{
    auto bytes = event(IN_CREATE, "file");
    bytes.pop_back();
    EXPECT_THROW(
        phosphor::dump::inotify::decodeEvents("/tmp", bytes, IN_CREATE),
        std::exception);
    bytes = event(IN_CREATE, "file");
    bytes.back() = 'x';
    EXPECT_THROW(
        phosphor::dump::inotify::decodeEvents("/tmp", bytes, IN_CREATE),
        std::exception);
}
} // namespace
