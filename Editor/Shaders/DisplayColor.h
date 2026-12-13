#pragma once
import ITonemapping;

[[SpecializationConstant]] uint outputPQ;

// The scene LUT already produces display RGB. Only convert sRGB guides and diagnostics.
float3 DisplaySRGB(float3 rgb)
{
    return outputPQ != 0 ? SrgbToPq(rgb) : rgb;
}
