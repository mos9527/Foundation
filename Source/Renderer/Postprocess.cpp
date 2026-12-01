#include "Postprocess.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include "Tables/ViewLUTs.hpp"

namespace Postprocess
{
namespace
{
template <size_t N>
constexpr std::array<ViewLUTEntry, N> ConvertEntries(::ViewLUTEntry const (&src)[N])
{
    std::array<ViewLUTEntry, N> dst{};
    for (size_t i = 0; i < N; ++i)
        dst[i] = {src[i].label, src[i].path};
    return dst;
}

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

bool ViewLUTLabelGreaterEqual(Pair<StringView, StringView> const& lhs,
                              Pair<StringView, StringView> const& rhs)
{
    int viewCompare = lhs.first.compare(rhs.first);
    if (viewCompare != 0)
        return viewCompare > 0;
    return lhs.second.compare(rhs.second) >= 0;
}

bool ViewLUTLabelLess(Pair<StringView, StringView> const& lhs,
                      Pair<StringView, StringView> const& rhs)
{
    int viewCompare = lhs.first.compare(rhs.first);
    if (viewCompare != 0)
        return viewCompare < 0;
    return lhs.second.compare(rhs.second) < 0;
}

std::array<ViewLUTEntry, kViewLUTSdrCount> const kEntriesSdr = ConvertEntries(kViewLUTsSdr);
std::array<ViewLUTEntry, kViewLUTHdrCount> const kEntriesHdr = ConvertEntries(kViewLUTsHdr);

// Krystek (1985) approximation to the Planckian locus in CIE 1960 UCS.
float2 PlanckianUV(float kelvin)
{
    float t = kelvin, t2 = t * t;
    return {(0.860117757f + 1.54118254e-4f * t + 1.28641212e-7f * t2) /
                (1.f + 8.42420235e-4f * t + 7.08145163e-7f * t2),
            (0.317398726f + 4.22806245e-5f * t + 4.20481691e-8f * t2) /
                (1.f - 2.89741816e-5f * t + 1.61456053e-7f * t2)};
}
} // namespace

mat3 WhiteBalanceMatrix(float kelvin, float tint)
{
    if (kelvin == 6500.f && tint == 0.f)
        return mat3(1.f);

    // GLM matrices take columns. Bradford adapts the source white in cone space.
    static const mat3 xyzToLMS{.8951f, -.7502f, .0389f, .2664f, 1.7135f, -.0685f, -.1614f, .0367f, 1.0296f};
    static const mat3 rgbToXYZ{.4123908f, .2126390f, .0193308f, .3575843f, .7151687f, .1191948f,
                               .1804808f, .0721923f, .9505322f};
    static const mat3 rgbToLMS = xyzToLMS * rgbToXYZ;
    static const mat3 lmsToRGB = inverse(rgbToLMS);
    static const float3 d65LMS = rgbToLMS * float3(1);
    const float2 d65UV{.1978300f, .3122133f};

    kelvin = std::clamp(kelvin, kMinTemperature, kMaxTemperature);
    const float2 locus = PlanckianUV(kelvin);
    const float2 tangent = normalize(locus - PlanckianUV(kelvin - 5.f));
    // Center the locus on D65 at 6500 K. Tint offsets the estimated illuminant
    // perpendicular to the locus, toward green for a magenta correction.
    const float2 uv = d65UV + (locus - PlanckianUV(6500.f)) +
        float2(tangent.y, -tangent.x) * (std::clamp(tint, -100.f, 100.f) * .0001f);
    const float3 whiteXYZ{1.5f * uv.x / uv.y, 1.f, (2.f - .5f * uv.x) / uv.y - 5.f};
    const float3 gain = d65LMS / (xyzToLMS * whiteXYZ);
    mat3 adapted = rgbToLMS;
    for (int i = 0; i < 3; ++i)
        adapted[i] *= gain;
    return lmsToRGB * adapted;
}

Span<ViewLUTEntry const> EnumerateViewLUTEntries(ViewLUTDomain domain)
{
    if (domain == ViewLUTDomain::HDR)
        return Span<ViewLUTEntry const>(kEntriesHdr.data(), kEntriesHdr.size());
    return Span<ViewLUTEntry const>(kEntriesSdr.data(), kEntriesSdr.size());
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

RHIResourceFormat GetPostprocessOutputFormat(bool hdr)
{
    return hdr ? RHIResourceFormat::A2B10G10R10Unorm : RHIResourceFormat::R8G8B8A8Unorm;
}

uint32_t ResolvePostprocessViewLutIndex(TextureHandle sdrViewLut, TextureHandle hdrViewLut, bool useHdrViewLut)
{
    TextureHandle const selected = useHdrViewLut ? hdrViewLut : sdrViewLut;
    return selected.IsValid() ? selected.index : UINT32_MAX;
}
} // namespace Postprocess
