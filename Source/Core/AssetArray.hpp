#pragma once
#include <atomic>
#include <cstring>
#include <mutex>
#include <functional>
#include "MemoryMapped.hpp"
#include "UUID.hpp"

namespace Foundation::Core
{
    // Cooked arrays borrow immutable file storage. Mutating a borrowed array creates a private copy.
    template <class T>
    class AssetArray
    {
        static_assert(std::is_trivially_copyable_v<T>);
        using Decode = std::function<void(Span<const uint8_t>, Span<T>)>;
        struct Deferred
        {
            AssetBytes input;
            size_t count;
            Decode decode;
            std::once_flag once;
            Vector<T> values;
            Deferred(Allocator* alloc, AssetBytes bytes, size_t n, Decode fn) :
                input(std::move(bytes)), count(n), decode(std::move(fn)), values(alloc) {}
            const T* Data()
            {
                std::call_once(once,
                               [this]
                               {
                                   values.resize(count);
                                   decode(input.Bytes(), values);
                               });
                return values.data();
            }
        };
        SharedPtr<Deferred> deferred;
        Vector<T> owned;
        AssetBytes mapped;

        struct Digest
        {
            enum State : uint8_t { Empty, Computing, Ready };
            std::atomic<State> state{Empty};
            FUUID value;

            Digest() = default;
            Digest(Digest const& other) noexcept
            {
                if (other.state.load(std::memory_order_acquire) == Ready)
                {
                    value = other.value;
                    state.store(Ready, std::memory_order_relaxed);
                }
            }
            Digest(Digest&& other) noexcept : Digest(other) { other.Reset(); }
            Digest& operator=(Digest other) noexcept
            {
                value = other.value;
                state.store(other.state.load(std::memory_order_relaxed), std::memory_order_relaxed);
                return *this;
            }
            void Reset() noexcept
            {
                if (state.load(std::memory_order_relaxed) != Empty)
                    state.store(Empty, std::memory_order_relaxed);
            }
        };
        mutable Digest digest;

        Vector<T>& Write()
        {
            digest.Reset();
            if (deferred)
            {
                auto p = deferred->Data();
                owned.assign(p, p + deferred->count);
                deferred.reset();
            }
            if (mapped)
            {
                owned.resize(size());
                if (!owned.empty())
                    std::memcpy(owned.data(), mapped.data(), mapped.size());
                mapped = {};
            }
            return owned;
        }

    public:
        using value_type = T;
        explicit AssetArray(Allocator* alloc = GLOBAL_ALLOC) : owned(alloc) {}
        void Borrow(AssetBytes source)
        {
            CHECK(source.size() % sizeof(T) == 0);
            clear();
            if (reinterpret_cast<uintptr_t>(source.data()) % alignof(T))
            {
                size_t n = source.size() / sizeof(T);
                DecodeOnRead(std::move(source), n, [](Span<const uint8_t> input, Span<T> dst)
                             { std::memcpy(dst.data(), input.data(), input.size()); });
            }
            else
                mapped = std::move(source);
        }
        void DecodeOnRead(AssetBytes source, size_t n, Decode fn)
        {
            clear();
            auto* alloc = owned.get_allocator().mResource;
            deferred = ConstructShared<Deferred>(alloc, alloc, std::move(source), n, std::move(fn));
        }
        AssetBytes const& Backing() const { return mapped; }
        // Cached until writable access. Finish writes through outstanding pointers before hashing.
        [[nodiscard]] FUUID ContentID() const
        {
            if (digest.state.load(std::memory_order_acquire) == Digest::Ready)
                return digest.value;
            auto* values = data();
            auto expected = Digest::Empty;
            if (digest.state.compare_exchange_strong(expected, Digest::Computing))
            {
                digest.value = FUUID::FromBytes(values, size() * sizeof(T));
                digest.state.store(Digest::Ready, std::memory_order_release);
                digest.state.notify_all();
            }
            else
                digest.state.wait(Digest::Computing, std::memory_order_acquire);
            return digest.value;
        }
        size_t size() const
        {
            if (deferred)
                return deferred->count;
            return mapped ? mapped.size() / sizeof(T) : owned.size();
        }
        bool empty() const { return size() == 0; }
        const T* data() const
        {
            if (deferred)
                return deferred->Data();
            return mapped ? reinterpret_cast<const T*>(mapped.data()) : owned.data();
        }
        T* data() { return Write().data(); }
        const T* begin() const { return data(); }
        const T* end() const { return data() + size(); }
        T* begin() { return data(); }
        T* end() { return data() + size(); }
        const T& operator[](size_t i) const { return data()[i]; }
        T& operator[](size_t i) { return Write()[i]; }
        const T& back() const { return data()[size() - 1]; }
        T& back() { return Write().back(); }
        void clear()
        {
            digest.Reset();
            deferred.reset();
            mapped = {};
            owned.clear();
        }
        void resize(size_t n) { Write().resize(n); }
        void resize(size_t n, T const& v) { Write().resize(n, v); }
        template <class... Args>
        void assign(Args&&... args)
        {
            clear();
            owned.assign(std::forward<Args>(args)...);
        }
        template <class... Args>
        T& emplace_back(Args&&... args)
        {
            return Write().emplace_back(std::forward<Args>(args)...);
        }
        void reserve(size_t n) { Write().reserve(n); }
        void insert(T* position, std::initializer_list<T> values)
        {
            auto& dst = Write();
            size_t offset = dst.empty() ? 0 : size_t(position - dst.data());
            dst.insert(dst.begin() + offset, values);
        }
        void push_back(T const& v) { Write().push_back(v); }
        AssetArray& operator=(std::initializer_list<T> init)
        {
            clear();
            owned = init;
            return *this;
        }
        AssetArray& operator=(Vector<T> v)
        {
            clear();
            owned = std::move(v);
            return *this;
        }
        friend bool operator==(AssetArray const& a, AssetArray const& b) { return std::ranges::equal(a, b); }
    };
} // namespace Foundation::Core
