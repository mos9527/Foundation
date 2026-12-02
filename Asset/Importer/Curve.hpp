#pragma once
#include <Asset/Scene.hpp>
namespace Asset
{
    bool PackCurve(Curve const& curve, FSerializedCurve& data, Vector<unsigned char>& payload);
}
