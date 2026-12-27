#pragma once
#include <bit>
#include <cstring>
#include "Document.hpp"

namespace Editor::DocumentIO
{
    inline constexpr uint32_t templateVersion = 11, projectVersion = 12;

    // The desktop format uses little-endian fixed-width scalars and explicitly ordered fields.
    static_assert(std::endian::native == std::endian::little && sizeof(int) == 4);
    class Writer
    {
    public:
        static constexpr bool loading = false;
        Vector<uint8_t>& bytes;
        void raw(void const* src, size_t size)
        {
            if (size)
            {
                auto* p = static_cast<uint8_t const*>(src);
                bytes.insert(bytes.end(), p, p + size);
            }
        }
        template <class T>
        void field(T const& value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            raw(&value, sizeof(value));
        }
        void field(bool value) { field(uint8_t(value)); }
        template <class T>
        void array(T const& v)
        {
            static_assert(std::is_trivially_copyable_v<typename T::value_type>);
            field(uint64_t(v.size()));
            raw(v.data(), v.size() * sizeof(typename T::value_type));
        }
        void field(String const& s) { array(s); }
        template <class T, class Fn>
        void list(T& v, Fn item)
        {
            field(uint64_t(v.size()));
            for (auto& element : v)
                item(element);
        }
        template <class... T>
        void operator()(T const&... values)
        {
            (field(values), ...);
        }
        template <class... T>
        void named(StringView, T const&... values)
        {
            (*this)(values...);
        }
        template <class Fn>
        void group(StringView, Fn fn)
        {
            fn();
        }
    };
    class Reader
    {
    public:
        static constexpr bool loading = true;
        Span<const uint8_t> bytes;
        bool ok{true};
        using FieldBytes = Pair<StringView, Span<const uint8_t>>;
        Vector<FieldBytes>* description{};
        AssetBytes backing;
        AssetBytes take(size_t count)
        {
            if (!ok || count > bytes.size()) { ok = false; return {}; }
            auto sub = bytes.first(count);
            bytes = bytes.subspan(count);
            if (backing) return backing.Slice(size_t(sub.data() - backing.data()), count);
            return AssetBytes::FromOwned(sub);
        }
        template<class T>
        AssetBytes arrayBytes()
        {
            uint64_t count{};
            field(count);
            if (!ok || count > UINT32_MAX || count > bytes.size() / sizeof(T)) { ok = false; return {}; }
            return take(size_t(count) * sizeof(T));
        }
        template<class T>
        void array(AssetArray<T>& out)
        {
            auto data = arrayBytes<T>();
            if (ok) out.Borrow(std::move(data));
        }
        bool Done() const { return ok && bytes.empty(); }
        void raw(void* dst, size_t size)
        {
            if (!ok || size > bytes.size())
            {
                ok = false;
                return;
            }
            if (size)
                std::memcpy(dst, bytes.data(), size);
            bytes = bytes.subspan(size);
        }
        template <class T>
        void field(T& value)
        {
            static_assert(std::is_trivially_copyable_v<T>);
            raw(&value, sizeof(value));
        }
        void field(bool& value)
        {
            uint8_t b{};
            field(b);
            ok &= b <= 1;
            value = b == 1;
        }
        template <class T>
        void array(T& v)
        {
            using E = typename T::value_type;
            static_assert(std::is_trivially_copyable_v<E>);
            uint64_t count{};
            field(count);
            if (count > bytes.size() / sizeof(E))
            {
                ok = false;
                return;
            }
            v.resize(size_t(count));
            raw(v.data(), v.size() * sizeof(E));
        }
        void field(String& s) { array(s); }
        template <class T, class Fn>
        void list(T& v, Fn item)
        {
            uint64_t count{};
            field(count);
            if (count > bytes.size() || count > INT32_MAX)
            {
                ok = false;
                return;
            }
            for (uint64_t i = 0; ok && i < count; ++i)
                item(v.emplace_back());
        }
        template <class... T>
        void operator()(T&... values)
        {
            (field(values), ...);
        }
        template <class Fn>
        void group(StringView name, Fn fn)
        {
            auto start = bytes;
            fn();
            if (description && ok)
                description->emplace_back(name, start.first(start.size() - bytes.size()));
        }
        template <class... T>
        void named(StringView names, T&... values)
        {
            if (!description)
            {
                (*this)(values...);
                return;
            }
            auto one = [&](auto& value)
            {
                auto comma = names.find(',');
                auto name = names.substr(0, comma);
                if (comma != StringView::npos)
                    names.remove_prefix(comma + 1);
                name.remove_prefix(name.find_first_not_of(' '));
                if (auto dot = name.find('.'); dot != StringView::npos)
                    name.remove_prefix(dot + 1);
                group(name, [&] { field(value); });
            };
            (one(values), ...);
        }
    };

    enum class MeshData : uint8_t { Triangles, Curve, TrianglesUV1, Morph };

    template<class A, class M>
    void MorphFields(A& a, M& mesh)
    {
        a.list(mesh.targets, [&](auto& target)
        {
            a.array(target.positions);
            a.array(target.normals);
            a.array(target.tangents);
            if constexpr (A::loading)
                for (auto size : {target.positions.size(), target.normals.size(), target.tangents.size()})
                    a.ok &= !size || size == mesh.vertices.size();
        });
        if constexpr (A::loading)
            a.ok &= !mesh.targets.empty();
    }

    inline void WriteMeshData(Writer& w, Asset::Mesh const& mesh)
    {
        w.array(mesh.vertices);
        w.array(mesh.indices);
        w.array(mesh.joints);
        w.array(mesh.weights);
        if (!mesh.targets.empty())
        {
            w(MeshData::Morph);
            w.array(mesh.lightmapUV);
            MorphFields(w, mesh);
            return;
        }
        w(mesh.curve ? MeshData::Curve : mesh.lightmapUV.empty() ? MeshData::Triangles : MeshData::TrianglesUV1);
        if (mesh.curve)
        {
            w(mesh.curve->bounds);
            w.array(mesh.curve->leaves);
        }
        else if (!mesh.lightmapUV.empty())
            w.array(mesh.lightmapUV);
    }
} // namespace Editor::DocumentIO
