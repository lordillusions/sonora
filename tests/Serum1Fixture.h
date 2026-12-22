#pragma once
// Synthetic FXP with one embedded sine, a stepped pitch, and Env 2 -> A position.
#include <juce_core/juce_core.h>
#include <bit>
#include <cmath>
#include <cstring>
#include <vector>

namespace sonora::test
{
inline std::vector<uint8_t> serum1Fixture(bool filterPatch = false, bool modern = false)
{
    std::vector<uint8_t> state(modern ? 172736 : 20704), table(8192);
    const auto write = [](std::vector<uint8_t>& bytes, size_t at, uint32_t value) {
        for (size_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    const auto param = [&](size_t index, float value) { write(state, 0x3460 + 4 * index, std::bit_cast<uint32_t>(value)); };
    param(0, .5f); param(1, .75f); param(2, .5f); param(3, .625f); param(4, .5f); param(5, .5f);
    param(10, .5f); param(38, 1); param(212, 1); param(222, .5f);
    state[20] = 3; state[26] = 11; state[33] = 0x80; state[35] = 0xff;
    write(state, 4, std::bit_cast<uint32_t>(-.25f)); write(state, 8, std::bit_cast<uint32_t>(1.f));
    write(state, 0x4968, 8192);
    if (filterPatch)
    {
        param(159, 1); param(135, .142f); param(136, .75f);
        param(162, 1); param(141, 1); param(142, 9.f / 95);
        const size_t start = modern ? 0x84d8 + 8 : 0x280, stride = modern ? 480 * 8 : 4 * 520;
        state[modern ? 0x84d8 + 0x2d10 : 0x1ae0] = 2;
        const auto point = [&](size_t offset, double value) {
            const auto data = std::bit_cast<uint64_t>(value);
            write(state, offset, (uint32_t) data);
            write(state, offset + 4, (uint32_t) (data >> 32));
        };
        point(start, .5);
        point(start + stride + 8, 1.);
        point(start + 2 * stride, 1.);
    }
    for (size_t i = 0; i < 2048; ++i)
        write(table, i * 4, std::bit_cast<uint32_t>(std::sin(6.2831853f * static_cast<float>(i) / 2048)));
    std::vector<uint8_t> result(60);
    const auto pack = [&](const std::vector<uint8_t>& input) {
        juce::MemoryOutputStream out;
        { juce::GZIPCompressorOutputStream zip(out); zip.write(input.data(), input.size()); }
        const auto* first = static_cast<const uint8_t*>(out.getData());
        result.insert(result.end(), first, first + out.getDataSize());
    };
    pack(state);
    const auto size = static_cast<uint32_t>(result.size() - 60);
    pack(table);
    result.resize(result.size() + 4);
    write(result, result.size() - 4, size);
    std::memcpy(result.data(), "CcnK", 4); std::memcpy(result.data() + 8, "FPCh", 4);
    std::memcpy(result.data() + 16, "XfsX", 4); std::memcpy(result.data() + 28, "Prism test", 10);
    result[15] = 1; result[27] = 1;
    write(result, 4, juce::ByteOrder::swap(static_cast<uint32_t>(result.size())));
    write(result, 56, juce::ByteOrder::swap(static_cast<uint32_t>(result.size() - 60)));
    return result;
}
}
