#include "ViewLUTs.hpp"
#include <cctype>

namespace Editor
{
    using namespace Foundation::Core;
    namespace
    {
        StringView Trim(StringView value)
        {
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
                value.remove_prefix(1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
                value.remove_suffix(1);
            return value;
        }

        Pair<StringView, StringView> SplitViewLUTLabel(StringView label)
        {
            size_t split = label.find(" / ");
            if (split == StringView::npos)
                return {Trim(label), StringView{}};
            return {Trim(label.substr(0, split)), Trim(label.substr(split + 3))};
        }

        bool ViewLUTLabelGreaterEqual(Pair<StringView, StringView> const& lhs, Pair<StringView, StringView> const& rhs)
        {
            int viewCompare = lhs.first.compare(rhs.first);
            if (viewCompare != 0)
                return viewCompare > 0;
            return lhs.second.compare(rhs.second) >= 0;
        }

        bool ViewLUTLabelLess(Pair<StringView, StringView> const& lhs, Pair<StringView, StringView> const& rhs)
        {
            int viewCompare = lhs.first.compare(rhs.first);
            if (viewCompare != 0)
                return viewCompare < 0;
            return lhs.second.compare(rhs.second) < 0;
        }
    } // namespace

    Span<ViewLUTEntry const> EnumerateViewLUTEntries(ViewLUTDomain domain)
    {
        if (domain == ViewLUTDomain::HDR)
            return kViewLUTsHdr;
        return kViewLUTsSdr;
    }

    int GetDefaultViewLUTIndex(ViewLUTDomain domain)
    {
        return domain == ViewLUTDomain::HDR ? kDefaultViewLUTHdr : kDefaultViewLUTSdr;
    }

    int GetExternalViewLUTIndex(ViewLUTDomain domain)
    {
        return static_cast<int>(EnumerateViewLUTEntries(domain).size());
    }

    uint32_t MatchViewLUTIndex(ViewLUTDomain domain, StringView view, StringView look, uint32_t defaultIndex)
    {
        if (view.empty())
            return defaultIndex;

        Span<ViewLUTEntry const> entries = EnumerateViewLUTEntries(domain);
        Optional<uint32_t> viewNoLook;
        Optional<uint32_t> lexicographic;
        Pair<StringView, StringView> lexicographicLabel;
        Pair<StringView, StringView> target{view, look};

        for (uint32_t i = 0; i < entries.size(); ++i)
        {
            Pair<StringView, StringView> candidate = SplitViewLUTLabel(entries[i].label);
            if (candidate.first == view && candidate.second == look)
                return i;
            if (candidate.first == view && candidate.second == "No Look")
                viewNoLook = i;
            if (ViewLUTLabelGreaterEqual(candidate, target) &&
                (!lexicographic.has_value() || ViewLUTLabelLess(candidate, lexicographicLabel)))
            {
                lexicographic = i;
                lexicographicLabel = candidate;
            }
        }

        if (viewNoLook.has_value())
            return *viewNoLook;
        if (lexicographic.has_value())
            return *lexicographic;
        return defaultIndex;
    }

    String ResolveSelectedViewLUTPath(ViewLUTDomain domain, int& index, String const& externalPath)
    {
        Span<ViewLUTEntry const> entries = EnumerateViewLUTEntries(domain);
        int const defaultIndex = GetDefaultViewLUTIndex(domain);
        int const externalIndex = static_cast<int>(entries.size());
        if (index == externalIndex && !externalPath.empty())
            return externalPath;

        if (index < 0 || index >= externalIndex)
            index = std::clamp(defaultIndex, 0, externalIndex - 1);
        return entries[index].path;
    }
} // namespace Editor
