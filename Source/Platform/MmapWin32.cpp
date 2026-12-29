#include "Mmap.hpp"
#include <Core/Logging.hpp>

#include <cerrno>
#include <cstring>
#include <limits>
#include <filesystem>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace Foundation::Platform {
namespace {

size_t CheckedSizeT(uint64_t value, const char* name)
{
    CHECK_MSG(value <= static_cast<uint64_t>(std::numeric_limits<size_t>::max()),
              "{} exceeds size_t range", name);
    return static_cast<size_t>(value);
}

HANDLE ToHandle(std::intptr_t handle)
{
    return reinterpret_cast<HANDLE>(handle);
}

std::intptr_t FromHandle(HANDLE handle)
{
    return reinterpret_cast<std::intptr_t>(handle);
}

Core::String LastSystemErrorString()
{
    DWORD error = GetLastError();
    if (error == 0)
        return {};

    LPSTR message = nullptr;
    DWORD length = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                      FORMAT_MESSAGE_IGNORE_INSERTS,
                                  nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                  reinterpret_cast<LPSTR>(&message), 0, nullptr);
    Core::String result;
    if (length != 0 && message != nullptr)
        result.assign(message, length);
    else
        result = Foundation::Core::Format("Windows error {}", error);
    if (message != nullptr)
        LocalFree(message);
    return result;
}

uint64_t GetFileSize64(HANDLE file)
{
    LARGE_INTEGER size{};
    CHECK_MSG(GetFileSizeEx(file, &size) != 0, "GetFileSizeEx failed: {}", LastSystemErrorString());
    CHECK_MSG(size.QuadPart >= 0, "File size is negative");
    return static_cast<uint64_t>(size.QuadPart);
}

void SetFileSize64(HANDLE file, uint64_t size)
{
    CHECK_MSG(size <= static_cast<uint64_t>(std::numeric_limits<LONGLONG>::max()),
              "File size exceeds Windows LARGE_INTEGER range");
    LARGE_INTEGER distance{};
    distance.QuadPart = static_cast<LONGLONG>(size);
    CHECK_MSG(SetFilePointerEx(file, distance, nullptr, FILE_BEGIN) != 0,
              "SetFilePointerEx failed: {}", LastSystemErrorString());
    CHECK_MSG(SetEndOfFile(file) != 0, "SetEndOfFile failed: {}", LastSystemErrorString());
}

void UnmapView(MmapState& state) noexcept
{
    if (state.data != nullptr)
    {
        UnmapViewOfFile(state.data);
        state.data = nullptr;
    }
    if (state.mapping != nullptr)
    {
        CloseHandle(static_cast<HANDLE>(state.mapping));
        state.mapping = nullptr;
    }
}

bool MapView(MmapState& state)
{
    if (state.size == 0)
        return true;

    DWORD protect = state.writable ? PAGE_READWRITE : PAGE_READONLY;
    HANDLE mapping = CreateFileMappingA(ToHandle(state.file), nullptr, protect, 0, 0, nullptr);
    if (!mapping) return false;
    state.mapping = mapping;

    DWORD desiredAccess = state.writable ? FILE_MAP_WRITE : FILE_MAP_READ;
    state.data = MapViewOfFile(mapping, desiredAccess, 0, 0, 0);
    return state.data != nullptr;
}

} // namespace

std::error_code ReplaceFileGeneration(Core::StringView source, Core::StringView destination)
{
    auto from = std::filesystem::u8path(source);
    std::error_code ec;
    auto to = std::filesystem::absolute(std::filesystem::u8path(destination), ec);
    if (ec) return ec;
    auto name = to.make_preferred().native();
    // Keep a terminating wide NUL for the Win32 path conversion. FileNameLength excludes it.
    DWORD size = DWORD(offsetof(FILE_RENAME_INFO, FileName) + (name.size() + 1) * sizeof(wchar_t));
    Core::Vector<uint8_t> storage(size, 0, GLOBAL_ALLOC);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->RootDirectory = nullptr;
    info->FileNameLength = DWORD(name.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, name.data(), info->FileNameLength);
    HANDLE h = CreateFileW(from.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {int(GetLastError()), std::system_category()};
    if (!SetFileInformationByHandle(h, FileRenameInfoEx, info, size))
        ec = {int(GetLastError()), std::system_category()};
    CloseHandle(h);
    return ec;
}

bool MmapOpen(MmapState& state, Core::StringView path, MmapAccess access)
{
    MmapClose(state);
    state.writable = access == MmapAccess::ReadWrite;
    Core::String pathString(path);

    DWORD desiredAccess = state.writable ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD shareMode = FILE_SHARE_READ | (state.writable ? 0 : FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    HANDLE file = CreateFileW(std::filesystem::u8path(pathString.c_str()).c_str(), desiredAccess, shareMode, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    state.file = FromHandle(file);
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file, &size) && size.QuadPart >= 0 && uint64_t(size.QuadPart) <= SIZE_MAX)
    {
        state.size = uint64_t(size.QuadPart);
        if (MapView(state))
        {
            // The section retains the file. Dropping the read handle lets Windows rename parent directories.
            if (!state.writable && state.mapping)
            {
                CloseHandle(file);
                state.file = -1;
            }
            return true;
        }
    }
    MmapClose(state);
    return false;
}

bool MmapOpenSharedReadOnly(MmapState& state, const wchar_t* name)
{
    MmapClose(state);
    state.mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!state.mapping)
        return false;
    state.data = MapViewOfFile(state.mapping, FILE_MAP_READ, 0, 0, 0);
    MEMORY_BASIC_INFORMATION region{};
    if (!state.data || !VirtualQuery(state.data, &region, sizeof(region)) || region.State != MEM_COMMIT ||
        (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    {
        MmapClose(state);
        return false;
    }
    state.size = region.RegionSize;
    return true;
}

void MmapCreate(MmapState& state, Core::StringView path, uint64_t size)
{
    MmapClose(state);
    state.writable = true;
    state.size = size;
    Core::String pathString(path);

    HANDLE file = CreateFileW(std::filesystem::u8path(pathString.c_str()).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK_MSG(file != INVALID_HANDLE_VALUE, "CreateFileW failed for {}: {}", pathString, LastSystemErrorString());
    state.file = FromHandle(file);
    SetFileSize64(file, size);
    CHECK_MSG(MapView(state), "Cannot map file: {}", LastSystemErrorString());
}

void MmapOpenOrCreate(MmapState& state, Core::StringView path, uint64_t size)
{
    MmapClose(state);
    state.writable = true;
    Core::String pathString(path);

    HANDLE file = CreateFileW(std::filesystem::u8path(pathString.c_str()).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK_MSG(file != INVALID_HANDLE_VALUE, "CreateFileW failed for {}: {}", pathString, LastSystemErrorString());
    state.file = FromHandle(file);
    uint64_t currentSize = GetFileSize64(file);
    if (currentSize != size)
        SetFileSize64(file, size);
    state.size = size;
    CHECK_MSG(MapView(state), "Cannot map file: {}", LastSystemErrorString());
}

void MmapResize(MmapState& state, uint64_t size)
{
    CHECK_MSG(MmapIsOpen(state), "Cannot resize a closed memory mapped file");
    CHECK_MSG(state.writable, "Cannot resize a read-only memory mapped file");
    if (state.size == size)
        return;

    MmapFlush(state, 0, std::numeric_limits<uint64_t>::max());
    UnmapView(state);
    SetFileSize64(ToHandle(state.file), size);
    state.size = size;
    CHECK_MSG(MapView(state), "Cannot map file: {}", LastSystemErrorString());
}

void MmapFlush(MmapState const& state, uint64_t offset, uint64_t size)
{
    if (!state.writable || state.data == nullptr || state.size == 0)
        return;

    CHECK_MSG(offset <= state.size, "Memory mapped flush offset is out of bounds");
    uint64_t flushSize = size == std::numeric_limits<uint64_t>::max() ? state.size - offset : size;
    CHECK_MSG(flushSize <= state.size - offset, "Memory mapped flush range is out of bounds");
    if (flushSize == 0)
        return;

    const unsigned char* flushBase = static_cast<const unsigned char*>(state.data) + offset;
    CHECK_MSG(FlushViewOfFile(flushBase, CheckedSizeT(flushSize, "Memory mapped flush size")) != 0,
              "FlushViewOfFile failed: {}", LastSystemErrorString());
}

void MmapClose(MmapState& state) noexcept
{
    UnmapView(state);
    if (state.file != -1)
    {
        CloseHandle(ToHandle(state.file));
        state.file = -1;
    }
    state.size = 0;
    state.writable = false;
}

bool MmapIsOpen(MmapState const& state) noexcept
{
    return state.file != -1 || state.mapping != nullptr;
}

} // namespace Foundation::Platform
