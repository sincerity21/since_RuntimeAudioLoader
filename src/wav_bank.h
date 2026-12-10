#pragma once

// Bank RIFF the game already plays for these cues: tag 0xFFFE, a 24-byte fmt,
// 16-bit samples, a JUNK chunk, then data. A tag-0x0001 WAV with a 16-byte fmt
// is a different layout. A 16-bit PCM file is wrapped into that bank layout.
// The wrap keeps the file's sample rate and channel count. It does not resample.
// A RIFF whose fmt tag is already 0xFFFE is copied through unchanged.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ral {

enum class BankKind {
    Wrapped = 0,
    Unchanged = 1,
    Rejected = 2
};

struct BankMedia {
    BankKind kind = BankKind::Rejected;
    std::vector<std::uint8_t> bytes;
    int sampleRate = 0;
    int channelCount = 0;
    std::string reason;
};

inline std::uint16_t ReadLe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<unsigned>(p[1]) << 8));
}

inline std::uint32_t ReadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0])
        | (static_cast<std::uint32_t>(p[1]) << 8)
        | (static_cast<std::uint32_t>(p[2]) << 16)
        | (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void WriteLe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

inline void WriteLe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
}

inline void AppendFourcc(std::vector<std::uint8_t>& out, const char text[5]) {
    out.push_back(static_cast<std::uint8_t>(text[0]));
    out.push_back(static_cast<std::uint8_t>(text[1]));
    out.push_back(static_cast<std::uint8_t>(text[2]));
    out.push_back(static_cast<std::uint8_t>(text[3]));
}

// AkChannelConfig dword: channel count in the low 8, type 1, speaker mask in the top 20.
// Mono 0x00004101 and stereo 0x00003102 match the PCM wems in the image.
// Masks for 3..8 channels are the usual speaker bits in that same packing.
inline std::uint32_t WwiseChannelConfig(unsigned channels) {
    std::uint32_t mask = 0;
    switch (channels) {
    case 1: mask = 0x4u; break;
    case 2: mask = 0x3u; break;
    case 3: mask = 0x7u; break;
    case 4: mask = 0x33u; break;
    case 5: mask = 0x37u; break;
    case 6: mask = 0x3Fu; break;
    case 7: mask = 0x13Fu; break;
    case 8: mask = 0x63Fu; break;
    default: mask = 0u; break;
    }
    return (static_cast<std::uint32_t>(channels) & 0xFFu) | (1u << 8) | (mask << 12);
}

inline BankMedia RejectBank(const char* reason) {
    BankMedia out;
    out.kind = BankKind::Rejected;
    out.reason = reason;
    return out;
}

inline BankMedia PrepareBankMedia(const std::uint8_t* data, std::size_t size) {
    if (!data || size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        return RejectBank("not a RIFF WAVE");
    }

    bool haveFmt = false;
    bool haveData = false;
    std::uint16_t tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t rate = 0;
    std::uint16_t align = 0;
    std::uint16_t bits = 0;
    std::size_t dataOff = 0;
    std::uint32_t dataSize = 0;

    std::size_t off = 12;
    while (off + 8 <= size) {
        const std::uint32_t chunkSize = ReadLe32(data + off + 4);
        if (chunkSize > size - (off + 8)) {
            break;
        }
        const std::uint8_t* chunk = data + off;
        const std::uint8_t* payload = data + off + 8;
        if (!haveFmt && std::memcmp(chunk, "fmt ", 4) == 0 && chunkSize >= 16) {
            haveFmt = true;
            tag = ReadLe16(payload + 0);
            channels = ReadLe16(payload + 2);
            rate = ReadLe32(payload + 4);
            align = ReadLe16(payload + 12);
            bits = ReadLe16(payload + 14);
        } else if (!haveData && std::memcmp(chunk, "data", 4) == 0) {
            haveData = true;
            dataOff = off + 8;
            dataSize = chunkSize;
        }
        off += 8u + static_cast<std::size_t>(chunkSize);
        if ((chunkSize & 1u) != 0 && off < size) {
            ++off;
        }
    }

    if (!haveFmt) {
        return RejectBank("no fmt chunk");
    }
    if (tag == 0xFFFE) {
        BankMedia out;
        out.kind = BankKind::Unchanged;
        out.bytes.assign(data, data + size);
        out.sampleRate = static_cast<int>(rate);
        out.channelCount = static_cast<int>(channels);
        return out;
    }
    if (tag != 0x0001 || bits != 16) {
        return RejectBank("not 16-bit PCM or a 0xFFFE bank RIFF");
    }
    if (channels == 0) {
        return RejectBank("channel count is zero");
    }
    if (rate == 0) {
        return RejectBank("sample rate is zero");
    }
    if (channels > 64) {
        return RejectBank("channel count is above 64");
    }
    const unsigned block = static_cast<unsigned>(channels) * 2u;
    if (align != block) {
        return RejectBank("PCM block align does not match 16-bit channels");
    }
    if (rate > (0xFFFFFFFFu / block)) {
        return RejectBank("sample rate does not fit the bank header");
    }
    if (!haveData) {
        return RejectBank("PCM data is missing");
    }
    if (dataSize == 0) {
        return RejectBank("PCM data is empty");
    }
    if (static_cast<std::size_t>(dataSize) > size - dataOff) {
        return RejectBank("PCM data is truncated");
    }
    if ((dataSize % block) != 0) {
        return RejectBank("PCM data is not a whole number of frames");
    }
    if (dataSize > 0xFFFFFFFFu - 64u) {
        return RejectBank("PCM data does not fit a RIFF size");
    }

    const std::uint32_t avg = rate * block;
    const std::uint32_t riffSize = 56u + dataSize;
    BankMedia out;
    out.kind = BankKind::Wrapped;
    out.sampleRate = static_cast<int>(rate);
    out.channelCount = static_cast<int>(channels);
    out.bytes.reserve(static_cast<std::size_t>(riffSize) + 8u);
    AppendFourcc(out.bytes, "RIFF");
    WriteLe32(out.bytes, riffSize);
    AppendFourcc(out.bytes, "WAVE");
    AppendFourcc(out.bytes, "fmt ");
    WriteLe32(out.bytes, 24u);
    WriteLe16(out.bytes, 0xFFFEu);
    WriteLe16(out.bytes, channels);
    WriteLe32(out.bytes, rate);
    WriteLe32(out.bytes, avg);
    WriteLe16(out.bytes, static_cast<std::uint16_t>(block));
    WriteLe16(out.bytes, 16u);
    WriteLe16(out.bytes, 6u);
    WriteLe16(out.bytes, 0u);
    WriteLe32(out.bytes, WwiseChannelConfig(channels));
    AppendFourcc(out.bytes, "JUNK");
    WriteLe32(out.bytes, 4u);
    WriteLe32(out.bytes, 0u);
    AppendFourcc(out.bytes, "data");
    WriteLe32(out.bytes, dataSize);
    out.bytes.insert(out.bytes.end(), data + dataOff, data + dataOff + dataSize);
    return out;
}

} // namespace ral
