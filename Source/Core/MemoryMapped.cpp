#include "MemoryMapped.hpp"
#include <Core/Logging.hpp>
#include <limits>
#ifdef __ANDROID__
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#endif

namespace Foundation::Core {
namespace {

Platform::MmapAccess ToPlatformAccess(MemoryMappedAccess access)
{
    return access == MemoryMappedAccess::ReadWrite ? Platform::MmapAccess::ReadWrite
                                                   : Platform::MmapAccess::ReadOnly;
}

size_t CheckedSizeT(uint64_t value, const char* name)
{
    CHECK_MSG(value <= static_cast<uint64_t>(std::numeric_limits<size_t>::max()),
              "{} exceeds size_t range", name);
    return static_cast<size_t>(value);
}

} // namespace

MemoryMappedFile::MemoryMappedFile(StringView path, MemoryMappedAccess access)
{
    Open(path, access);
}

MemoryMappedFile::MemoryMappedFile(StringView path, uint64_t size)
{
    Create(path, size);
}

MemoryMappedFile::~MemoryMappedFile()
{
    Close();
}

MemoryMappedFile::MemoryMappedFile(MemoryMappedFile&& other) noexcept
{
    mState = other.mState;
    other.mState = {};
}

MemoryMappedFile& MemoryMappedFile::operator=(MemoryMappedFile&& other) noexcept
{
    if (this != &other)
    {
        Close();
        mState = other.mState;
        other.mState = {};
    }
    return *this;
}

void MemoryMappedFile::Open(StringView path, MemoryMappedAccess access)
{
    CHECK_MSG(TryOpen(path, access), "Cannot map file {}", path);
}

bool MemoryMappedFile::TryOpen(StringView path, MemoryMappedAccess access)
{
    return Platform::MmapOpen(mState, path, ToPlatformAccess(access));
}

void MemoryMappedFile::Create(StringView path, uint64_t size)
{
    Platform::MmapCreate(mState, path, size);
}

void MemoryMappedFile::OpenOrCreate(StringView path, uint64_t size)
{
    Platform::MmapOpenOrCreate(mState, path, size);
}

void MemoryMappedFile::Resize(uint64_t size)
{
    Platform::MmapResize(mState, size);
}

void MemoryMappedFile::Flush(uint64_t offset, uint64_t size) const
{
    Platform::MmapFlush(mState, offset, size);
}

void MemoryMappedFile::Close() noexcept
{
    Platform::MmapClose(mState);
}

bool MemoryMappedFile::IsOpen() const noexcept
{
    return Platform::MmapIsOpen(mState);
}

unsigned char* MemoryMappedFile::MutableData()
{
    CHECK_MSG(mState.writable, "Memory mapped file is read-only");
    return static_cast<unsigned char*>(mState.data);
}

Span<const unsigned char> MemoryMappedFile::Bytes() const
{
    return { Data(), CheckedSizeT(mState.size, "Memory mapped file size") };
}

Span<unsigned char> MemoryMappedFile::MutableBytes()
{
    return { MutableData(), CheckedSizeT(mState.size, "Memory mapped file size") };
}

AssetBytes AssetBytes::Open(StringView path)
{
    auto file = ConstructShared<MemoryMappedFile>(GLOBAL_ALLOC);
    if (!file->TryOpen(path, MemoryMappedAccess::ReadOnly)) return {};
    return {file, file->Bytes()};
}

#ifdef __ANDROID__
AssetBytes AssetBytes::MapDescriptor(int fd, uint64_t offset, uint64_t length)
{
    struct stat stat{};
    if (fstat(fd, &stat) != 0 || stat.st_size < 0 || offset > uint64_t(stat.st_size) ||
        length > uint64_t(stat.st_size) - offset || !length) return {};
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return {};
    size_t delta = size_t(offset % uint64_t(pageSize));
    if (length > SIZE_MAX - delta) return {};
    size_t size = delta + size_t(length);
    void* base = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, off_t(offset - delta));
    if (base == MAP_FAILED) return {};
    SharedPtr<void> owner(base, [size](void* address) { munmap(address, size); }, StlAllocator<uint8_t>{GLOBAL_ALLOC});
    return {std::move(owner), {static_cast<const uint8_t*>(base) + delta, size_t(length)}};
}
#endif

AssetBytes AssetBytes::FromOwned(Vector<uint8_t> data)
{
    auto storage = ConstructShared<const Vector<uint8_t>>(GLOBAL_ALLOC, std::move(data));
    return {storage, *storage};
}

AssetBytes AssetBytes::FromOwned(Span<const uint8_t> data)
{
    return FromOwned(Vector<uint8_t>(data.begin(), data.end(), GLOBAL_ALLOC));
}

AssetBytes AssetBytes::Slice(size_t offset, size_t size) const
{
    CHECK(offset <= bytes.size() && size <= bytes.size() - offset);
    return {owner, bytes.subspan(offset, size)};
}

MappedInputStream::Buffer::Buffer(Span<const uint8_t> bytes)
{
    static char empty;
    auto* p = bytes.empty() ? &empty : reinterpret_cast<char*>(const_cast<uint8_t*>(bytes.data()));
    setg(p, p, p + bytes.size());
}

MappedInputStream::Buffer::pos_type MappedInputStream::Buffer::seekoff(
    off_type off, std::ios_base::seekdir dir, std::ios_base::openmode)
{
    auto* origin = dir == std::ios_base::beg ? eback() : dir == std::ios_base::cur ? gptr() : egptr();
    if (off < eback() - origin || off > egptr() - origin) return pos_type(-1);
    setg(eback(), origin + off, egptr());
    return pos_type(gptr() - eback());
}

MappedInputStream::Buffer::pos_type MappedInputStream::Buffer::seekpos(pos_type pos, std::ios_base::openmode mode)
{
    return seekoff(off_type(pos), std::ios_base::beg, mode);
}

MappedInputStream::MappedInputStream(StringView path)
    : std::istream(nullptr), source(AssetBytes::Open(path)), buffer(source.Bytes())
{
    rdbuf(&buffer);
    if (!source) setstate(std::ios::failbit);
}

} // namespace Foundation::Core
