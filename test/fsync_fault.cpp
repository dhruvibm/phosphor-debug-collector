#include "fsync_fault.hpp"

#include <sys/stat.h>

#include <cerrno>
namespace
{
unsigned directoriesToPass{};
unsigned directoryFailures{};
bool fileFailure{};
unsigned filesToPass{};
} // namespace
namespace dump_test
{
void failDirectorySyncAfter(unsigned successfulCalls, unsigned failures)
{
    directoriesToPass = successfulCalls;
    directoryFailures = failures;
}
void failFileSyncAfter(unsigned successfulCalls)
{
    filesToPass = successfulCalls;
    fileFailure = true;
}
void failFileSync()
{
    failFileSyncAfter(0);
}
void clearSyncFault()
{
    directoriesToPass = directoryFailures = 0;
    fileFailure = false;
}
} // namespace dump_test
extern "C" int __real_fsync(int fd);
extern "C" int __wrap_fsync(int fd)
{
    struct stat attributes{};
    if (::fstat(fd, &attributes) == 0)
    {
        if (S_ISDIR(attributes.st_mode) && directoryFailures)
        {
            if (directoriesToPass)
                --directoriesToPass;
            else
            {
                --directoryFailures;
                errno = EIO;
                return -1;
            }
        }
        if (S_ISREG(attributes.st_mode) && fileFailure)
        {
            if (filesToPass)
                --filesToPass;
            else
            {
                fileFailure = false;
                errno = EIO;
                return -1;
            }
        }
    }
    return __real_fsync(fd);
}
