// Piecewise linear display-space palette, also used by the viewport legend.
float3 ProbeHeat(float t)
{
    if (t < 0) return float3(.26,.27,.29);
    float3 blue = float3(.10,.29,.95), teal = float3(.05,.82,.76);
    float3 yellow = float3(1,.82,.17), red = float3(.98,.15,.07);
    t = saturate(t) * 3;
    return t < 1 ? lerp(blue,teal,t) : t < 2 ? lerp(teal,yellow,t-1) : lerp(yellow,red,t-2);
}
