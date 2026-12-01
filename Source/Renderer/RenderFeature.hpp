#pragma once
#include <Core/Container.hpp>
#include <algorithm>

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
};

template <typename Context, auto DefaultPoint>
void BuildRenderFeatures(Context& ctx, decltype(DefaultPoint) point,
                         Foundation::Core::Span<const RenderFeature<Context, DefaultPoint>> features)
{
    Foundation::Core::Vector<RenderFeature<Context, DefaultPoint>> ordered{GLOBAL_ALLOC};
    for (auto const& f : features)
        if (f.callback && f.injectionPoint == point)
            ordered.push_back(f);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto const& a, auto const& b) { return a.order < b.order; });
    for (auto const& f : ordered)
        f.callback(ctx, f.config);
}
