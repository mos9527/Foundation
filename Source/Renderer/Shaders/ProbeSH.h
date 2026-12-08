// RGB is already cosine convolved and divided by pi.
struct PackedSH { uint words[14]; };

float3 EvaluateProbeSH(PackedSH sh, float basis[9])
{
    float3 value = 0;
    [unroll] for (uint j=0;j<9;j++)
    {
        uint a=sh.words[(3*j)/2], b=sh.words[(3*j)/2+1];
        uint3 bits = (j&1) ? uint3(a>>16,b,b>>16) : uint3(a,a>>16,b);
        value += basis[j]*f16tof32(bits&65535u);
    }
    return value;
}
