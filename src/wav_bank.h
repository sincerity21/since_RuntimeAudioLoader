#pragma once

// Bank RIFF formats supported by AC7's Wwise AkFileParser (0x0225488F):
// - Standard 16-bit PCM WAV (tag 0x0001) and Windows 16-bit WAVE_FORMAT_EXTENSIBLE PCM
//   (tag 0xFFFE, 40-byte fmt, KSDATAFORMAT_SUBTYPE_PCM) are wrapped into Wwise's 24-byte
//   0xFFFE bank PCM layout (JUNK + optional preserved smpl loop chunk + data). Sample rate
//   and channel count are preserved without resampling.
// - Already-packed Wwise bank RIFFs (.wav or .wem) with 24-byte PCM (tag 0xFFFE, cbSize 6),
//   Wwise Vorbis (tag 0xFFFF, fmt >= 24 B), or Wwise ADPCM (tag 0x0002, fmt >= 24 B) are
//   validated and copied through unchanged.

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

enum class BankCodec {
    Unknown = 0,
    PcmWrapped = 1,
    BankPcm = 2,
    BankVorbis = 3,
    BankAdpcm = 4
};

struct BankMedia {
    BankKind kind = BankKind::Rejected;
    BankCodec codec = BankCodec::Unknown;
    std::vector<std::uint8_t> bytes;
    int sampleRate = 0;
    int channelCount = 0;
    bool hasSmpl = false;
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
    bool haveSmpl = false;
    std::size_t fmtOff = 0;
    std::uint32_t fmtSize = 0;
    std::uint16_t tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t rate = 0;
    std::uint16_t align = 0;
    std::uint16_t bits = 0;
    std::uint16_t cbSize = 0;
    std::size_t smplOff = 0;
    std::uint32_t smplSize = 0;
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
            fmtOff = off + 8;
            fmtSize = chunkSize;
            tag = ReadLe16(payload + 0);
            channels = ReadLe16(payload + 2);
            rate = ReadLe32(payload + 4);
            align = ReadLe16(payload + 12);
            bits = ReadLe16(payload + 14);
            cbSize = (chunkSize >= 18) ? ReadLe16(payload + 16) : 0u;
        } else if (!haveSmpl && std::memcmp(chunk, "smpl", 4) == 0 && chunkSize >= 36) {
            haveSmpl = true;
            smplOff = off + 8;
            smplSize = chunkSize;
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

    // Wwise Vorbis (0xFFFF) or Wwise ADPCM (0x0002) bank RIFF (.wem / .wav).
    if (tag == 0xFFFFu || tag == 0x0002u) {
        if (fmtSize < 24u) {
            return RejectBank("Wwise Vorbis/ADPCM fmt chunk is smaller than 24 bytes");
        }
        if (channels == 0 || channels > 64) {
            return RejectBank("invalid channel count in Wwise Vorbis/ADPCM RIFF");
        }
        if (rate == 0) {
            return RejectBank("sample rate is zero in Wwise Vorbis/ADPCM RIFF");
        }
        if (!haveData || dataSize == 0 || static_cast<std::size_t>(dataSize) > size - dataOff) {
            return RejectBank("Wwise Vorbis/ADPCM data chunk is missing or empty");
        }
        BankMedia out;
        out.kind = BankKind::Unchanged;
        out.codec = (tag == 0xFFFFu) ? BankCodec::BankVorbis : BankCodec::BankAdpcm;
        out.bytes.assign(data, data + size);
        out.sampleRate = static_cast<int>(rate);
        out.channelCount = static_cast<int>(channels);
        out.hasSmpl = haveSmpl;
        return out;
    }

    bool wrapPcm = false;
    if (tag == 0xFFFEu) {
        if (fmtSize >= 40u && cbSize >= 22u) {
            // Standard Windows WAVE_FORMAT_EXTENSIBLE: check KSDATAFORMAT_SUBTYPE_PCM GUID.
            static const std::uint8_t kPcmGuid[16] = {
                0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
            };
            if (std::memcmp(data + fmtOff + 24u, kPcmGuid, 16) != 0) {
                return RejectBank("WAVE_FORMAT_EXTENSIBLE is not PCM");
            }
            if (bits != 16u) {
                return RejectBank("WAVE_FORMAT_EXTENSIBLE PCM is not 16-bit");
            }
            wrapPcm = true;
        } else if (fmtSize == 24u && cbSize == 6u) {
            // Native Wwise 24-byte bank PCM RIFF.
            if (bits != 16u) {
                return RejectBank("Wwise 0xFFFE bank PCM is not 16-bit");
            }
            if (channels == 0 || channels > 64) {
                return RejectBank("invalid channel count in Wwise 0xFFFE bank PCM");
            }
            if (rate == 0) {
                return RejectBank("sample rate is zero in Wwise 0xFFFE bank PCM");
            }
            if (!haveData || dataSize == 0 || static_cast<std::size_t>(dataSize) > size - dataOff) {
                return RejectBank("Wwise 0xFFFE bank PCM data is missing or empty");
            }
            BankMedia out;
            out.kind = BankKind::Unchanged;
            out.codec = BankCodec::BankPcm;
            out.bytes.assign(data, data + size);
            out.sampleRate = static_cast<int>(rate);
            out.channelCount = static_cast<int>(channels);
            out.hasSmpl = haveSmpl;
            return out;
        } else {
            return RejectBank("invalid 0xFFFE fmt chunk (need 24-byte Wwise PCM or 40-byte 16-bit WAVE_FORMAT_EXTENSIBLE)");
        }
    } else if (tag == 0x0001u && bits == 16u) {
        wrapPcm = true;
    }

    if (!wrapPcm) {
        return RejectBank("not 16-bit PCM or a supported Wwise bank RIFF (.wav/.wem)");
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

    const std::uint32_t smplPad = (haveSmpl && (smplSize & 1u) != 0) ? 1u : 0u;
    const std::uint64_t extraSmpl = haveSmpl
        ? (8ull + static_cast<std::uint64_t>(smplSize) + static_cast<std::uint64_t>(smplPad))
        : 0ull;
    if (static_cast<std::uint64_t>(dataSize) + 64ull + extraSmpl > 0xFFFFFFFFull) {
        return RejectBank("PCM data does not fit a RIFF size");
    }

    const std::uint32_t avg = rate * block;
    const std::uint32_t riffSize = static_cast<std::uint32_t>(56ull + extraSmpl + static_cast<std::uint64_t>(dataSize));
    BankMedia out;
    out.kind = BankKind::Wrapped;
    out.codec = BankCodec::PcmWrapped;
    out.sampleRate = static_cast<int>(rate);
    out.channelCount = static_cast<int>(channels);
    out.hasSmpl = haveSmpl;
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
    if (haveSmpl) {
        AppendFourcc(out.bytes, "smpl");
        WriteLe32(out.bytes, smplSize);
        out.bytes.insert(out.bytes.end(), data + smplOff, data + smplOff + smplSize);
        if (smplPad != 0) {
            out.bytes.push_back(0u);
        }
    }
    AppendFourcc(out.bytes, "data");
    WriteLe32(out.bytes, dataSize);
    out.bytes.insert(out.bytes.end(), data + dataOff, data + dataOff + dataSize);
    return out;
}

} // namespace ral
