#pragma once
#include "Container.hpp"
#include <Platform/Mmap.hpp>
#include <cstdint>
#include <limits>
#include <istream>
#include <utility>

namespace Foundation::Core {

enum class MemoryMappedAccess
{
    ReadOnly,
    ReadWrite,
};

class MemoryMappedFile
{
    Platform::MmapState mState{};

public:
    MemoryMappedFile() = default;
    MemoryMappedFile(StringView path, MemoryMappedAccess access);
    MemoryMappedFile(StringView path, uint64_t size);
    ~MemoryMappedFile();

    MemoryMappedFile(MemoryMappedFile const&) = delete;
    MemoryMappedFile& operator=(MemoryMappedFile const&) = delete;

    MemoryMappedFile(MemoryMappedFile&& other) noexcept;
    MemoryMappedFile& operator=(MemoryMappedFile&& other) noexcept;

    bool TryOpen(StringView path, MemoryMappedAccess access);
#ifdef _WIN32
    // Open an existing named section. Size() is the readable, page-rounded view, not a payload length.
    bool TryOpenSharedReadOnly(const wchar_t* name) { return Platform::MmapOpenSharedReadOnly(mState, name); }
#endif
    void Open(StringView path, MemoryMappedAccess access);
    void Create(StringView path, uint64_t size);
    void OpenOrCreate(StringView path, uint64_t size);
    void Resize(uint64_t size);
    void Flush(uint64_t offset = 0, uint64_t size = std::numeric_limits<uint64_t>::max()) const;
    void Close() noexcept;

    [[nodiscard]] bool IsOpen() const noexcept;
    [[nodiscard]] bool IsMapped() const noexcept { return mState.data != nullptr; }
    [[nodiscard]] bool IsWritable() const noexcept { return mState.writable; }
    [[nodiscard]] bool Empty() const noexcept { return mState.size == 0; }
    [[nodiscard]] uint64_t Size() const noexcept { return mState.size; }

    [[nodiscard]] const unsigned char* Data() const noexcept { return static_cast<const unsigned char*>(mState.data); }
    [[nodiscard]] unsigned char* MutableData();
    [[nodiscard]] Span<const unsigned char> Bytes() const;
    [[nodiscard]] Span<unsigned char> MutableBytes();
};

// Immutable bytes with a shared lifetime. Slices keep the file generation (or generated buffer) alive.
class AssetBytes
{
    SharedPtr<const void> owner;
    Span<const uint8_t> bytes;
public:
    AssetBytes() = default;
    AssetBytes(AssetBytes const&) = default;
    AssetBytes& operator=(AssetBytes const&) = default;
    AssetBytes(AssetBytes&& other) noexcept : owner(std::move(other.owner)), bytes(std::exchange(other.bytes, {})) {}
    AssetBytes& operator=(AssetBytes&& other) noexcept
    {
        owner = std::move(other.owner);
        bytes = std::exchange(other.bytes, {});
        return *this;
    }
    AssetBytes(SharedPtr<const void> storage, Span<const uint8_t> view)
        : owner(std::move(storage)), bytes(view) {}
    static AssetBytes Open(StringView path);
    static AssetBytes Open(std::u8string_view path) { return Open(StringView(reinterpret_cast<char const*>(path.data()), path.size())); }
#ifdef __ANDROID__
    // The caller owns the descriptor and can close it once the range has been mapped.
    static AssetBytes MapDescriptor(int fd, uint64_t offset, uint64_t length);
#endif
    static AssetBytes FromOwned(Vector<uint8_t> data);
    static AssetBytes FromOwned(Span<const uint8_t> data);
    AssetBytes Slice(size_t offset, size_t size) const;
    explicit operator bool() const { return bool(owner); }
    Span<const uint8_t> Bytes() const { return bytes; }
    const uint8_t* data() const { return bytes.data(); }
    size_t size() const { return bytes.size(); }
    bool empty() const { return bytes.empty(); }
    auto begin() const { return bytes.begin(); }
    auto end() const { return bytes.end(); }
};

// Seekable decoder input over a mapping. The decoder may seek relative to any origin.
class MappedInputStream : public std::istream
{
    class Buffer : public std::streambuf
    {
    public:
        explicit Buffer(Span<const uint8_t> bytes);
        pos_type seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode) override;
        pos_type seekpos(pos_type pos, std::ios_base::openmode mode) override;
    };
    AssetBytes source;
    Buffer buffer;
public:
    explicit MappedInputStream(StringView path);
    explicit MappedInputStream(std::u8string_view path)
        : MappedInputStream(StringView(reinterpret_cast<char const*>(path.data()), path.size())) {}
};

} // namespace Foundation::Core
