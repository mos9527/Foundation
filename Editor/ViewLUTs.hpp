#pragma once
#include <Core/Container.hpp>
#include "Tables/ViewLUTs.hpp"

namespace Editor
{
    enum class ViewLUTDomain
    {
        SDR,
        HDR,
    };

    [[nodiscard]] Foundation::Core::Span<ViewLUTEntry const> EnumerateViewLUTEntries(ViewLUTDomain domain);
    [[nodiscard]] int GetDefaultViewLUTIndex(ViewLUTDomain domain);
    [[nodiscard]] int GetExternalViewLUTIndex(ViewLUTDomain domain);
    [[nodiscard]] uint32_t MatchViewLUTIndex(ViewLUTDomain domain, Foundation::Core::StringView view,
                                             Foundation::Core::StringView look, uint32_t defaultIndex);
    [[nodiscard]] Foundation::Core::String ResolveSelectedViewLUTPath(ViewLUTDomain domain, int& index,
                                                                      Foundation::Core::String const& externalPath);
} // namespace Editor
