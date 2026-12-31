"""Complete Slang's SPIR-V interface for one flat, per-primitive fragment input.

Slang 2026.8 only decorates the mesh output. Edit the binary directly so that
debug source strings, line numbers and instruction IDs survive byte for byte.
"""
import struct
import sys
from pathlib import Path

# spirv/unified1/spirv.hpp
OP_EXTENSION, OP_ENTRY_POINT, OP_CAPABILITY = 10, 15, 17
OP_FUNCTION, OP_VARIABLE, OP_DECORATE = 54, 59, 71
FRAGMENT, INPUT = 4, 1
FLAT, LOCATION, PER_PRIMITIVE_EXT = 14, 30, 5271
MESH_SHADING_EXT = 5283
EXTENSION = b"SPV_EXT_mesh_shader\0"


def decorate(data, location):
    if len(data) < 20 or len(data) % 4 or data[:4] != b"\x03\x02\x23\x07":
        raise ValueError("Expected little-endian SPIR-V")
    inputs, at_location, flat, per_primitive = set(), {}, set(), set()
    fragment = capability = extension = False
    pos = end_caps = 20
    while pos < len(data):
        op, count = struct.unpack_from("<HH", data, pos)
        end = pos + count * 4
        if count == 0 or end > len(data):
            raise ValueError("Invalid SPIR-V instruction length")
        if op == OP_FUNCTION:
            break
        if op == OP_CAPABILITY:
            end_caps = end
            capability |= struct.unpack_from("<I", data, pos + 4)[0] == MESH_SHADING_EXT
        elif op == OP_EXTENSION:
            extension |= data[pos + 4:end] == EXTENSION
        elif op == OP_ENTRY_POINT:
            fragment |= struct.unpack_from("<I", data, pos + 4)[0] == FRAGMENT
        elif op == OP_VARIABLE:
            _, target, storage = struct.unpack_from("<III", data, pos + 4)
            if storage == INPUT:
                inputs.add(target)
        elif op == OP_DECORATE:
            target, kind = struct.unpack_from("<II", data, pos + 4)
            if kind == LOCATION and struct.unpack_from("<I", data, pos + 12)[0] == location:
                at_location[target] = pos
            elif kind == FLAT:
                flat.add(target)
            elif kind == PER_PRIMITIVE_EXT:
                per_primitive.add(target)
        pos = end

    candidates = inputs.intersection(at_location)
    if not fragment or len(candidates) != 1 or not candidates <= flat:
        raise ValueError(f"Expected one flat fragment input at location {location}")
    target = candidates.pop()
    if target in per_primitive:
        return data  # Already emitted by the compiler.
    prefix = b""
    if not capability:
        prefix += struct.pack("<HHI", OP_CAPABILITY, 2, MESH_SHADING_EXT)
    if not extension:
        prefix += struct.pack("<HH", OP_EXTENSION, 1 + len(EXTENSION) // 4) + EXTENSION
    pos = at_location[target]
    decoration = struct.pack("<HHII", OP_DECORATE, 3, target, PER_PRIMITIVE_EXT)
    return data[:end_caps] + prefix + data[end_caps:pos] + decoration + data[pos:]


if __name__ == "__main__":
    path = Path(sys.argv[1])
    original = path.read_bytes()
    patched = decorate(original, int(sys.argv[2]))
    if patched != original:
        path.write_bytes(patched)
