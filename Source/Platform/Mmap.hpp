#pragma once
#include <Core/Container.hpp>
#include <cstdint>
#include <system_error>

namespace Foundation::Platform {

struct MmapState
{
    void* data{};
    uint64_t size{};
    bool writable{};
    std::intptr_t file{-1};
    void* mapping{};
};

enum class MmapAccess
{
    ReadOnly,
    ReadWrite,
};

// Atomically publish a new asset generation while readers retain the old mapping.
std::error_code ReplaceFileGeneration(Core::StringView source, Core::StringView destination);
bool MmapOpen(MmapState& state, Core::StringView path, MmapAccess access);
#ifdef _WIN32
bool MmapOpenSharedReadOnly(MmapState& state, const wchar_t* name);
#endif
void MmapCreate(MmapState& state, Core::StringView path, uint64_t size);
void MmapOpenOrCreate(MmapState& state, Core::StringView path, uint64_t size);
void MmapResize(MmapState& state, uint64_t size);
void MmapFlush(MmapState const& state, uint64_t offset, uint64_t size);
void MmapClose(MmapState& state) noexcept;
[[nodiscard]] bool MmapIsOpen(MmapState const& state) noexcept;

} // namespace Foundation::Platform
