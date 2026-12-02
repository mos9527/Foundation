import IFlags;

public uint2 PTLightingStep(PTLightingSampling mode)
{
    return uint2(PTLightingStepX(mode), PTLightingStepY(mode));
}

// RELAX BLACK uses parity zero for diffuse and parity one for specular.
public uint PTDiffuseColumn(uint row, uint frame)
{
    return (row ^ frame) & 1u;
}
