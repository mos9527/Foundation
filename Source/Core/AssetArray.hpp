#pragma once
#include <cstring>
#include <mutex>
#include "MemoryMapped.hpp"

namespace Foundation::Core
{
    // Cooked arrays borrow immutable file storage. Mutating a borrowed array creates a private copy.
    template <class T>
    class AssetArray
    {
        static_assert(std::is_trivially_copyable_v<T>);
        using Decode = void (*)(Span<const uint8_t>, Span<T>);
        struct Deferred
        {
            AssetBytes input;
            size_t count;
            Decode decode;
            std::once_flag once;
            Vector<T> values;
            Deferred(Allocator* alloc, AssetBytes bytes, size_t n, Decode fn) :
                input(std::move(bytes)), count(n), decode(fn), values(alloc) {}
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

        Vector<T>& Write()
        {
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
            deferred = ConstructShared<Deferred>(alloc, alloc, std::move(source), n, fn);
        }
        AssetBytes const& Backing() const { return mapped; }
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
            size_t offset = empty() ? 0 : size_t(position - data());
            owned.insert(owned.begin() + offset, values);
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
