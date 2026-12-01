#pragma once
#include <Core/Container.hpp>
#include <algorithm>

enum class RendererKind
{
    Raster,
    Progressive,
    Realtime
};

// Callbacks declare passes during graph setup. Config referenced by a pass's record
// callback must outlive the graph so parameters can be edited between frames.
template <typename Context, auto DefaultPoint>
struct RenderFeature
{
    using Callback = void (*)(Context&, void const*);
    int order{};
    void const* config{};
    decltype(DefaultPoint) injectionPoint{DefaultPoint};
    Callback callback{};
    bool (*supportsRenderer)(RendererKind){}; // Unrestricted by default.

    bool SupportsRenderer(RendererKind kind) const { return !supportsRenderer || supportsRenderer(kind); }
};

template <typename Context, auto DefaultPoint>
void BuildRenderFeatures(Context& ctx, decltype(DefaultPoint) point,
                         Foundation::Core::Span<const RenderFeature<Context, DefaultPoint>> features,
                         RendererKind kind = RendererKind::Raster)
{
    Foundation::Core::Vector<RenderFeature<Context, DefaultPoint>> ordered{GLOBAL_ALLOC};
    for (auto const& f : features)
        if (f.callback && f.injectionPoint == point && f.SupportsRenderer(kind))
            ordered.push_back(f);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto const& a, auto const& b) { return a.order < b.order; });
    for (auto const& f : ordered)
        f.callback(ctx, f.config);
}
