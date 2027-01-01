#pragma once

// ac7-portable-core: Self-contained x86-64 instruction-length decoder and RIP-relative
// prologue relocator for +-2 GB near-trampolines.
// Pure C++14 (MSVC 14.0 /MT /W4 /WX), KERNEL32.dll-only.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ac7p {

struct DecodedInsn {
    std::uint8_t len;
    std::uint8_t opcodeOffset;
    std::uint8_t ripDispOffset; // Valid when hasRipRel == true
    std::uint8_t relImmOffset;  // Valid when relKind != RelKind::None
    std::uint8_t jccCondition;  // Low 4 bits (0..15) for Jcc
    bool         hasRipRel;
    bool         isRet;
    bool         isInt3OrNop;
    bool         valid;

    enum class RelKind : std::uint8_t {
        None     = 0,
        Call32   = 1, // E8 rel32
        Jmp32    = 2, // E9 rel32
        Jcc32    = 3, // 0F 80..8F rel32
        Jmp8     = 4, // EB rel8
        Jcc8     = 5, // 70..7F rel8
    } relKind;
};

namespace detail {

inline bool IsLegacyPrefix(std::uint8_t b) {
    return b == 0x26u || b == 0x2Eu || b == 0x36u || b == 0x3Eu ||
           b == 0x64u || b == 0x65u || b == 0x66u || b == 0x67u ||
           b == 0xF0u || b == 0xF2u || b == 0xF3u;
}

inline bool OpcodeHasModRm1(std::uint8_t op) {
    if (op <= 0x3Fu) {
        const std::uint8_t lo = op & 0x07u;
        return lo <= 0x03u;
    }
    if (op == 0x63u || op == 0x69u || op == 0x6Bu) return true;
    if (op >= 0x80u && op <= 0x8Fu && op != 0x8Eu && op != 0x8Cu) return true;
    if (op == 0x8Cu || op == 0x8Eu) return true;
    if (op == 0xC0u || op == 0xC1u || op == 0xC6u || op == 0xC7u) return true;
    if (op >= 0xD0u && op <= 0xD3u) return true;
    if (op >= 0xD8u && op <= 0xDFu) return true;
    if (op == 0xF6u || op == 0xF7u || op == 0xFEu || op == 0xFFu) return true;
    return false;
}

inline bool OpcodeHasModRm0F(std::uint8_t op) {
    // 0F 00..03, 0F 0D, 0F 10..1F, 0F 28..2F, 0F 40..7F, 0F 90..9F, 0F A3..A5, 0F AB..AF,
    // 0F B0..BF, 0F C0..C7, 0F D0..FF all take ModRM (0F 77 = EMMS does not, 0F 80..8F = Jcc32 does not).
    if (op <= 0x03u || op == 0x0Du) return true;
    if (op >= 0x10u && op <= 0x2Fu && !(op >= 0x20u && op <= 0x23u)) return true;
    if (op >= 0x20u && op <= 0x23u) return true;
    if (op >= 0x40u && op <= 0x76u) return true;
    if (op >= 0x78u && op <= 0x7Fu) return true;
    if (op >= 0x90u && op <= 0x9Fu) return true;
    if (op >= 0xA3u && op <= 0xA5u) return true;
    if (op >= 0xABu && op <= 0xAFu) return true;
    if (op >= 0xB0u && op <= 0xBFu) return true;
    if (op >= 0xC0u && op <= 0xC7u) return true;
    if (op >= 0xD0u) return true;
    return false;
}

inline bool ParseModRm(
    const std::uint8_t* code,
    std::size_t maxLen,
    std::size_t& pos,
    bool hasAddrSizePrefix,
    std::uint8_t& outReg,
    bool& outHasRipRel,
    std::uint8_t& outRipDispOff)
{
    if (pos >= maxLen) {
        return false;
    }
    const std::uint8_t modrm = code[pos++];
    const std::uint8_t mod   = static_cast<std::uint8_t>((modrm >> 6) & 0x03u);
    const std::uint8_t reg   = static_cast<std::uint8_t>((modrm >> 3) & 0x07u);
    const std::uint8_t rm    = static_cast<std::uint8_t>(modrm & 0x07u);
    outReg = reg;

    if (mod == 3u) {
        return true;
    }
    if (hasAddrSizePrefix) {
        // 32-bit addressing mode in x64 still uses SIB + disp8/disp32 identically, except mod==0 rm==5 is disp32 (not RIP).
    }
    if (rm == 4u) {
        if (pos >= maxLen) {
            return false;
        }
        const std::uint8_t sib  = code[pos++];
        const std::uint8_t base = static_cast<std::uint8_t>(sib & 0x07u);
        if (mod == 0u && base == 5u) {
            if (pos + 4u > maxLen) return false;
            pos += 4u;
            return true;
        }
    } else if (mod == 0u && rm == 5u) {
        if (pos + 4u > maxLen) {
            return false;
        }
        if (!hasAddrSizePrefix) {
            outHasRipRel  = true;
            outRipDispOff = static_cast<std::uint8_t>(pos);
        }
        pos += 4u;
        return true;
    }

    if (mod == 1u) {
        if (pos + 1u > maxLen) return false;
        pos += 1u;
    } else if (mod == 2u) {
        if (pos + 4u > maxLen) return false;
        pos += 4u;
    }
    return true;
}

} // namespace detail

inline DecodedInsn DecodeX64Insn(const std::uint8_t* code, std::size_t maxLen) {
    DecodedInsn d;
    std::memset(&d, 0, sizeof(d));
    if (!code || maxLen == 0u) {
        return d;
    }

    std::size_t pos = 0u;
    bool p66 = false;
    bool p67 = false;
    bool rexW = false;
    std::uint8_t rex = 0u;

    while (pos < maxLen && pos < 15u && detail::IsLegacyPrefix(code[pos])) {
        if (code[pos] == 0x66u) p66 = true;
        if (code[pos] == 0x67u) p67 = true;
        ++pos;
    }
    if (pos >= maxLen || pos >= 15u) {
        return d;
    }

    // VEX 2-byte (C5) or 3-byte (C4) prefixes (cannot be combined with REX).
    if (code[pos] == 0xC5u || code[pos] == 0xC4u) {
        const bool vex3 = (code[pos] == 0xC4u);
        const std::size_t vexHdrLen = vex3 ? 3u : 2u;
        if (pos + vexHdrLen + 1u > maxLen) {
            return d;
        }
        std::uint8_t mmmmm = 1u; // 0F
        if (vex3) {
            mmmmm = static_cast<std::uint8_t>(code[pos + 1u] & 0x1Fu);
        }
        pos += vexHdrLen;
        d.opcodeOffset = static_cast<std::uint8_t>(pos);
        const std::uint8_t op = code[pos++];
        if (mmmmm == 1u && (op == 0x77u)) {
            // VZEROUPPER / VZEROALL
            d.len = static_cast<std::uint8_t>(pos);
            d.valid = (pos <= 15u);
            return d;
        }
        std::uint8_t modReg = 0u;
        if (!detail::ParseModRm(code, maxLen, pos, p67, modReg, d.hasRipRel, d.ripDispOffset)) {
            return d;
        }
        if (mmmmm == 3u || (mmmmm == 1u && (op == 0x70u || op == 0x71u || op == 0x72u || op == 0x73u ||
                                            op == 0xC2u || op == 0xC4u || op == 0xC5u || op == 0xC6u)))
        {
            if (pos + 1u > maxLen) return d;
            pos += 1u;
        }
        d.len   = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // REX prefix (0x40..0x4F)
    if ((code[pos] & 0xF0u) == 0x40u) {
        rex  = code[pos++];
        rexW = (rex & 0x08u) != 0u;
        if (pos >= maxLen || pos >= 15u) {
            return d;
        }
    }

    d.opcodeOffset = static_cast<std::uint8_t>(pos);
    const std::uint8_t op1 = code[pos++];

    if (op1 == 0x0Fu) {
        if (pos >= maxLen) {
            return d;
        }
        const std::uint8_t op2 = code[pos++];

        // 3-byte opcodes: 0F 38 xx (no imm), 0F 3A xx (imm8)
        if (op2 == 0x38u || op2 == 0x3Au) {
            if (pos >= maxLen) return d;
            ++pos; // op3
            std::uint8_t modReg = 0u;
            if (!detail::ParseModRm(code, maxLen, pos, p67, modReg, d.hasRipRel, d.ripDispOffset)) {
                return d;
            }
            if (op2 == 0x3Au) {
                if (pos + 1u > maxLen) return d;
                pos += 1u;
            }
            d.len = static_cast<std::uint8_t>(pos);
            d.valid = (pos <= 15u);
            return d;
        }

        // Jcc rel32 (0F 80..8F)
        if (op2 >= 0x80u && op2 <= 0x8Fu) {
            if (pos + 4u > maxLen) return d;
            d.relKind      = DecodedInsn::RelKind::Jcc32;
            d.relImmOffset = static_cast<std::uint8_t>(pos);
            d.jccCondition = static_cast<std::uint8_t>(op2 & 0x0Fu);
            pos += 4u;
            d.len = static_cast<std::uint8_t>(pos);
            d.valid = (pos <= 15u);
            return d;
        }

        // Simple 2-byte no-operand instructions (0F 05 SYSCALL, 0F 0B UD2, 0F 31 RDTSC, 0F 77 EMMS, 0F A0..A2, 0F A8..AA, 0F C8..CF BSWAP)
        if (op2 == 0x05u || op2 == 0x0Bu || op2 == 0x31u || op2 == 0x77u ||
            (op2 >= 0xA0u && op2 <= 0xA2u) || (op2 >= 0xA8u && op2 <= 0xAAu) ||
            (op2 >= 0xC8u && op2 <= 0xCFu))
        {
            d.len = static_cast<std::uint8_t>(pos);
            d.valid = (pos <= 15u);
            return d;
        }

        if (!detail::OpcodeHasModRm0F(op2)) {
            return d; // Unknown/unsupported 0F opcode -> refuse safely.
        }
        std::uint8_t modReg = 0u;
        if (!detail::ParseModRm(code, maxLen, pos, p67, modReg, d.hasRipRel, d.ripDispOffset)) {
            return d;
        }
        // 0F opcodes with trailing imm8
        if (op2 == 0x70u || op2 == 0x71u || op2 == 0x72u || op2 == 0x73u ||
            op2 == 0xA4u || op2 == 0xACu || op2 == 0xBAu ||
            op2 == 0xC2u || op2 == 0xC4u || op2 == 0xC5u || op2 == 0xC6u)
        {
            if (pos + 1u > maxLen) return d;
            pos += 1u;
        }
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // 1-byte opcodes
    if (op1 == 0x90u || op1 == 0xCCu) {
        d.isInt3OrNop = true;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }
    if (op1 == 0xC3u || op1 == 0xCBu) {
        d.isRet = true;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }
    if (op1 == 0xC2u || op1 == 0xCAu) {
        if (pos + 2u > maxLen) return d;
        d.isRet = true;
        pos += 2u;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // Direct relative control transfer
    if (op1 == 0xE8u || op1 == 0xE9u) {
        if (pos + 4u > maxLen) return d;
        d.relKind      = (op1 == 0xE8u) ? DecodedInsn::RelKind::Call32 : DecodedInsn::RelKind::Jmp32;
        d.relImmOffset = static_cast<std::uint8_t>(pos);
        pos += 4u;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }
    if (op1 == 0xEBu || (op1 >= 0x70u && op1 <= 0x7Fu)) {
        if (pos + 1u > maxLen) return d;
        d.relKind      = (op1 == 0xEBu) ? DecodedInsn::RelKind::Jmp8 : DecodedInsn::RelKind::Jcc8;
        d.relImmOffset = static_cast<std::uint8_t>(pos);
        d.jccCondition = static_cast<std::uint8_t>(op1 & 0x0Fu);
        pos += 1u;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // Simple 1-byte register/stack/flag/string instructions (no ModRM, no imm)
    if ((op1 >= 0x50u && op1 <= 0x5Fu) ||
        (op1 >= 0x91u && op1 <= 0x9Fu) ||
        (op1 >= 0xA4u && op1 <= 0xA7u) ||
        (op1 >= 0xAAu && op1 <= 0xAFu) ||
        op1 == 0xC9u || op1 == 0xF5u || (op1 >= 0xF8u && op1 <= 0xFDu))
    {
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // ModRM-based 1-byte instructions
    if (detail::OpcodeHasModRm1(op1)) {
        std::uint8_t modReg = 0u;
        if (!detail::ParseModRm(code, maxLen, pos, p67, modReg, d.hasRipRel, d.ripDispOffset)) {
            return d;
        }
        std::size_t immSize = 0u;
        if (op1 == 0x80u || op1 == 0x82u || op1 == 0x83u || op1 == 0x6Bu ||
            op1 == 0xC0u || op1 == 0xC1u || op1 == 0xC6u)
        {
            immSize = 1u;
        } else if (op1 == 0x81u || op1 == 0x69u || op1 == 0xC7u) {
            immSize = (p66 && !rexW) ? 2u : 4u;
        } else if (op1 == 0xF6u && (modReg == 0u || modReg == 1u)) {
            immSize = 1u;
        } else if (op1 == 0xF7u && (modReg == 0u || modReg == 1u)) {
            immSize = (p66 && !rexW) ? 2u : 4u;
        }
        if (pos + immSize > maxLen) return d;
        pos += immSize;
        d.len = static_cast<std::uint8_t>(pos);
        d.valid = (pos <= 15u);
        return d;
    }

    // Immediate-only 1-byte instructions
    std::size_t immSize = 0u;
    if ((op1 <= 0x3Fu && (op1 & 0x07u) == 0x04u) ||
        op1 == 0x6Au || op1 == 0xA8u || (op1 >= 0xB0u && op1 <= 0xB7u) ||
        op1 == 0xCDu || (op1 >= 0xE0u && op1 <= 0xE7u))
    {
        immSize = 1u;
    } else if ((op1 <= 0x3Fu && (op1 & 0x07u) == 0x05u) ||
               op1 == 0x68u || op1 == 0xA9u)
    {
        immSize = (p66 && !rexW) ? 2u : 4u;
    } else if (op1 >= 0xB8u && op1 <= 0xBFu) {
        immSize = rexW ? 8u : (p66 ? 2u : 4u);
    } else if (op1 == 0xC8u) {
        immSize = 3u;
    } else if (op1 >= 0xA0u && op1 <= 0xA3u) {
        immSize = p67 ? 4u : 8u;
    } else {
        return d; // Unknown opcode -> fail closed.
    }

    if (pos + immSize > maxLen) {
        return d;
    }
    pos += immSize;
    d.len = static_cast<std::uint8_t>(pos);
    d.valid = (pos <= 15u);
    return d;
}

// Computes exact instruction-aligned byte count >= `minStealLen` (typically 14 bytes for FF 25).
inline bool ComputeSafeStealLen(
    const std::uint8_t* code,
    std::size_t maxInspect,
    std::size_t minStealLen,
    std::size_t maxStealLen,
    std::size_t& outStealLen,
    bool allowTailPaddingAfterRet = false)
{
    outStealLen = 0u;
    if (!code || minStealLen == 0u || maxStealLen < minStealLen || maxInspect < minStealLen) {
        return false;
    }
    std::size_t pos = 0u;
    bool sawRet = false;
    while (pos < minStealLen) {
        if (pos >= maxInspect) {
            return false;
        }
        const DecodedInsn ins = DecodeX64Insn(code + pos, maxInspect - pos);
        if (!ins.valid || ins.len == 0u) {
            return false;
        }
        if (sawRet) {
            if (!allowTailPaddingAfterRet || !ins.isInt3OrNop) {
                return false;
            }
        }
        if (ins.isRet) {
            sawRet = true;
        }
        pos += ins.len;
        if (pos > maxStealLen) {
            return false;
        }
    }
    outStealLen = pos;
    return true;
}

// Relocates `stealLen` bytes from `src` (at runtime address `srcAddr`) into `dst` (at `dstAddr`,
// allocated within +-2 GB of `srcAddr`). Writes relocated bytes count to `outDstLen`.
inline bool RelocatePrologueNear(
    const std::uint8_t* src,
    std::size_t stealLen,
    std::uint64_t srcAddr,
    std::uint8_t* dst,
    std::uint64_t dstAddr,
    std::size_t dstCap,
    std::size_t& outDstLen)
{
    outDstLen = 0u;
    if (!src || !dst || stealLen == 0u) {
        return false;
    }

    std::size_t sPos = 0u;
    std::size_t dPos = 0u;
    bool stoppedAtRet = false;

    while (sPos < stealLen) {
        const DecodedInsn ins = DecodeX64Insn(src + sPos, stealLen - sPos);
        if (!ins.valid || ins.len == 0u || sPos + ins.len > stealLen) {
            return false;
        }
        if (stoppedAtRet) {
            // Do not copy trailing INT3 padding after a leaf RET into the trampoline body.
            if (!ins.isInt3OrNop) {
                return false;
            }
            sPos += ins.len;
            continue;
        }

        const std::uint64_t origInsnAddr = srcAddr + sPos;
        const std::uint64_t origNextRip  = origInsnAddr + ins.len;

        if (ins.relKind == DecodedInsn::RelKind::Jmp8 || ins.relKind == DecodedInsn::RelKind::Jcc8) {
            const std::int8_t rel8 = static_cast<std::int8_t>(src[sPos + ins.relImmOffset]);
            const std::int64_t target = static_cast<std::int64_t>(origNextRip) + static_cast<std::int64_t>(rel8);
            // Refuse internal short jump inside the stolen span (rare).
            if (target >= static_cast<std::int64_t>(srcAddr) &&
                target < static_cast<std::int64_t>(srcAddr + stealLen))
            {
                return false;
            }
            const bool isJmp = (ins.relKind == DecodedInsn::RelKind::Jmp8);
            const std::size_t emitLen = isJmp ? 5u : 6u;
            if (dPos + emitLen > dstCap) {
                return false;
            }
            const std::int64_t dstNextRip = static_cast<std::int64_t>(dstAddr + dPos + emitLen);
            const std::int64_t newDisp = target - dstNextRip;
            if (newDisp < -0x7FFFFFFFLL - 1LL || newDisp > 0x7FFFFFFFLL) {
                return false;
            }
            const std::int32_t disp32 = static_cast<std::int32_t>(newDisp);
            if (isJmp) {
                dst[dPos] = 0xE9u;
                std::memcpy(dst + dPos + 1u, &disp32, sizeof(disp32));
            } else {
                dst[dPos]      = 0x0Fu;
                dst[dPos + 1u] = static_cast<std::uint8_t>(0x80u | ins.jccCondition);
                std::memcpy(dst + dPos + 2u, &disp32, sizeof(disp32));
            }
            dPos += emitLen;
            sPos += ins.len;
            continue;
        }

        if (dPos + ins.len > dstCap) {
            return false;
        }
        std::memcpy(dst + dPos, src + sPos, ins.len);

        if (ins.relKind == DecodedInsn::RelKind::Call32 ||
            ins.relKind == DecodedInsn::RelKind::Jmp32 ||
            ins.relKind == DecodedInsn::RelKind::Jcc32)
        {
            std::int32_t oldDisp = 0;
            std::memcpy(&oldDisp, src + sPos + ins.relImmOffset, sizeof(oldDisp));
            const std::int64_t target     = static_cast<std::int64_t>(origNextRip) + static_cast<std::int64_t>(oldDisp);
            const std::int64_t dstNextRip = static_cast<std::int64_t>(dstAddr + dPos + ins.len);
            const std::int64_t newDisp    = target - dstNextRip;
            if (newDisp < -0x7FFFFFFFLL - 1LL || newDisp > 0x7FFFFFFFLL) {
                return false;
            }
            const std::int32_t disp32 = static_cast<std::int32_t>(newDisp);
            std::memcpy(dst + dPos + ins.relImmOffset, &disp32, sizeof(disp32));
        } else if (ins.hasRipRel) {
            std::int32_t oldDisp = 0;
            std::memcpy(&oldDisp, src + sPos + ins.ripDispOffset, sizeof(oldDisp));
            const std::int64_t target     = static_cast<std::int64_t>(origNextRip) + static_cast<std::int64_t>(oldDisp);
            const std::int64_t dstNextRip = static_cast<std::int64_t>(dstAddr + dPos + ins.len);
            const std::int64_t newDisp    = target - dstNextRip;
            if (newDisp < -0x7FFFFFFFLL - 1LL || newDisp > 0x7FFFFFFFLL) {
                return false;
            }
            const std::int32_t disp32 = static_cast<std::int32_t>(newDisp);
            std::memcpy(dst + dPos + ins.ripDispOffset, &disp32, sizeof(disp32));
        }

        if (ins.isRet) {
            stoppedAtRet = true;
        }
        dPos += ins.len;
        sPos += ins.len;
    }

    outDstLen = dPos;
    return true;
}

} // namespace ac7p
