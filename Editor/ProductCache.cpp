#include "ProductCache.hpp"
#include "ProjectLibrary.hpp"
#include <cerrno>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <stdio.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Editor
{
    namespace fs = std::filesystem;

    static std::error_code InstallNew(fs::path const& temp, fs::path const& destination)
    {
#ifdef _WIN32
        if (MoveFileExW(temp.c_str(), destination.c_str(), 0))
            return {};
        return {int(GetLastError()), std::system_category()};
#else
#if defined(__APPLE__) || (defined(__linux__) && defined(SYS_renameat2))
#if defined(__APPLE__)
        if (renamex_np(temp.c_str(), destination.c_str(), RENAME_EXCL) == 0)
#else
        if (syscall(SYS_renameat2, AT_FDCWD, temp.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) == 0)
#endif
            return {};
        if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
            return {errno, std::generic_category()};
#endif
        std::error_code ec;
        fs::create_hard_link(temp, destination, ec);
        return ec;
#endif
    }

    String InstallCacheFile(fs::path const& temp, fs::path const& destination,
                            std::function<bool()> const& validExisting)
    {
        auto ec = InstallNew(temp, destination);
        if (!ec || validExisting())
            return {};
        return Format("Could not install cache file {} ({}: {}).", ProjectLibrary::Text(destination),
                      ec.value(), ec.message());
    }
}
