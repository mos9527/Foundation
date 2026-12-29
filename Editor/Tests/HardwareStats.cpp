#include "../HardwareMonitor.hpp"
#include <Core/MemoryMapped.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace Editor;

int main()
{
    VideoMemory memory{70, 100};
    CHECK(memory.Available() == 30 && memory.OverBudget() == 0);
    memory.used = 130;
    CHECK(memory.Available() == 0 && memory.OverBudget() == 30);
    memory.used = 100;
    CHECK(memory.Available() == 0 && memory.OverBudget() == 0);

    // Deliberately pad both tables to exercise producer-specified strides.
    constexpr uint32_t header = 40, stride = 1340, count = 8, gpuStride = 1320;
    constexpr uint32_t table = header + stride * count;
    std::array<uint8_t, table + 2 * gpuStride> bytes{};
    auto put = [&](size_t at, uint32_t value) { std::memcpy(bytes.data() + at, &value, 4); };
    put(0, 0x4d41484d);
    put(4, 0x20000);
    put(8, header);
    put(12, count);
    put(16, stride);
    put(20, 100);
    put(24, 2);
    put(28, gpuStride);
    constexpr char id[] = "VEN_1002&DEV_7550&";
    std::memcpy(bytes.data() + table + gpuStride, id, sizeof(id));
    auto sensor = [&](int i, uint32_t index, uint32_t source, float value)
    {
        size_t row = header + stride * i;
        put(row + 1300, std::bit_cast<uint32_t>(value));
        put(row + 1316, index);
        put(row + 1320, source);
    };
    sensor(0, 1, 0x30, 92);
    sensor(1, 0, 0x30, 5);
    sensor(2, 1, 0x20, 2500);
    sensor(3, UINT32_MAX, 0x90, 47);
    sensor(4, 1, 0x90, 100);
    sensor(5, 1, 0x61, 212);
    sensor(6, 1, 0x31, std::numeric_limits<float>::max());
    sensor(7, UINT32_MAX, 0xa0, std::numeric_limits<float>::quiet_NaN());
    auto sample = ReadHardwareMonitor(bytes, id, 101);
    CHECK(sample.gpuLoad == 92 && sample.gpuClock == 2500 && sample.gpuWatts == 212);
    CHECK(sample.cpuLoad == 47 && !sample.cpuClock && !sample.gpuMemoryMB);
    CHECK(!ReadHardwareMonitor(bytes, id, 111).cpuLoad);
    CHECK(!ReadHardwareMonitor(std::span(bytes).first(31), id, 100).cpuLoad);
    CHECK(!ReadHardwareMonitor(std::span(bytes).first(bytes.size() - 1), id, 100).cpuLoad);
    std::memcpy(bytes.data() + table, id, sizeof(id));
    sample = ReadHardwareMonitor(bytes, id, 100);
    CHECK(!sample.gpuLoad && sample.cpuLoad == 47);
    put(12, UINT32_MAX);
    CHECK(!ReadHardwareMonitor(bytes, id, 100).cpuLoad);
    put(12, count);
    put(0, 0xdead);
    CHECK(!ReadHardwareMonitor(bytes, id, 100).cpuLoad);

#ifdef _WIN32
    auto name = L"Local\\FoundationTest-" + std::to_wstring(GetCurrentProcessId());
    Foundation::Core::MemoryMappedFile view;
    CHECK(!view.TryOpenSharedReadOnly(name.c_str()));
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, name.c_str());
    CHECK(mapping);
    auto* writer = static_cast<uint8_t*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 64));
    CHECK(writer);
    writer[63] = 72;
    CHECK(view.TryOpenSharedReadOnly(name.c_str()) && view.IsOpen() && !view.IsWritable());
    CHECK(view.Size() >= 64 && view.Bytes()[63] == 72);
    UnmapViewOfFile(writer);
    CloseHandle(mapping);
    view.Close();
    CHECK(!view.IsOpen() && !view.TryOpenSharedReadOnly(name.c_str()));
#endif
}
