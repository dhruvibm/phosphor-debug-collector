#pragma once
namespace dump_test
{
// Fail one matching syscall after the requested number of successful calls.
void failDirectorySyncAfter(unsigned successfulCalls = 0,
                            unsigned failures = 1);
void failFileSync();
void failFileSyncAfter(unsigned successfulCalls);
void clearSyncFault();
} // namespace dump_test
