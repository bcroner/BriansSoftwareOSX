// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "Arm64Assembler.hpp"
#include <bit>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace bosx::kernel::emu {

namespace {
struct AsmError : std::runtime_error { using std::runtime_error::runtime_error; };

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string toUpper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

struct Reg {
    uint32_t num = 31;
    bool sf = true;
    bool isSp = false;
};

std::optional<Reg> parseReg(const std::string& tok) {
    const std::string t = toUpper(trim(tok));
    if (t == "SP")  return Reg{31, true, true};
    if (t == "WSP") return Reg{31, false, true};
    if (t == "XZR") return Reg{31, true, false};
    if (t == "WZR") return Reg{31, false, false};
    if (t == "FP")  return Reg{29, true, false};
    if (t == "LR")  return Reg{30, true, false};
    if (t.size() < 2 || t.size() > 3 || (t[0] != 'X' && t[0] != 'W')) return std::nullopt;
    uint32_t v = 0;
    for (size_t i = 1; i < t.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(t[i]))) return std::nullopt;
        v = v * 10 + static_cast<uint32_t>(t[i] - '0');
    }
    if (v > 30) return std::nullopt;
    return Reg{v, t[0] == 'X', false};
}

// Immediates are 64-bit patterns: "#-1" and "#0xFFFFFFFFFFFFFFFF" are the same value.
std::optional<int64_t> parseImm(const std::string& tok) {
    std::string t = trim(tok);
    if (!t.empty() && t[0] == '#') t = trim(t.substr(1));
    if (t.size() == 3 && t[0] == '\'' && t[2] == '\'') return static_cast<unsigned char>(t[1]);
    bool neg = false;
    if (!t.empty() && (t[0] == '-' || t[0] == '+')) { neg = t[0] == '-'; t = t.substr(1); }
    if (t.empty() || !std::isdigit(static_cast<unsigned char>(t[0]))) return std::nullopt;
    // Leading zeros are decimal, not octal.
    const bool hex = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
    char* end = nullptr;
    errno = 0;
    const unsigned long long v = std::strtoull(t.c_str(), &end, hex ? 16 : 10);
    if (*end != '\0' || errno == ERANGE) return std::nullopt;
    return static_cast<int64_t>(neg ? 0ULL - v : v);
}

std::vector<std::string> splitOperands(const std::string& rest) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < rest.size(); ++i) {
        const char c = rest[i];
        if (quote) {
            cur.push_back(c);
            if (c == '\\' && i + 1 < rest.size()) cur.push_back(rest[++i]);
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        if (c == '[') depth++;
        if (c == ']') depth--;
        if (c == ',' && depth == 0) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (quote) throw AsmError("unterminated string");
    if (depth != 0) throw AsmError("unbalanced brackets");
    if (!trim(cur).empty() || !out.empty()) out.push_back(trim(cur));
    for (const auto& o : out) if (o.empty()) throw AsmError("empty operand");
    return out;
}

std::string stripComment(const std::string& line) {
    char quote = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == ';' || (c == '/' && i + 1 < line.size() && line[i + 1] == '/')) {
            return line.substr(0, i);
        }
    }
    return line;
}

std::string parseString(const std::string& tok) {
    const std::string t = trim(tok);
    if (t.size() < 2 || t.front() != '"' || t.back() != '"') throw AsmError("expected a quoted string");
    std::string out;
    for (size_t i = 1; i + 1 < t.size(); ++i) {
        if (t[i] != '\\') { out.push_back(t[i]); continue; }
        switch (t[++i]) {
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'r': out.push_back('\r'); break;
            case '0': out.push_back('\0'); break;
            case '\\': case '"': case '\'': out.push_back(t[i]); break;
            default: throw AsmError(std::string("unknown escape \\") + t[i]);
        }
    }
    return out;
}

std::optional<uint32_t> condCode(const std::string& cc) {
    static const std::unordered_map<std::string, uint32_t> codes = {
        {"EQ", 0}, {"NE", 1}, {"CS", 2}, {"HS", 2}, {"CC", 3}, {"LO", 3}, {"MI", 4}, {"PL", 5}, {"VS", 6}, {"VC", 7},
        {"HI", 8}, {"LS", 9}, {"GE", 10}, {"LT", 11}, {"GT", 12}, {"LE", 13}, {"AL", 14}};
    auto it = codes.find(toUpper(trim(cc)));
    if (it == codes.end()) return std::nullopt;
    return it->second;
}

// Encodes a logical immediate as N:immr:imms (13 bits), or nothing if it is not representable.
std::optional<uint32_t> encodeBitmask(uint64_t v, bool sf) {
    if (!sf) {
        if (v >> 32 && v >> 32 != 0xFFFFFFFFu) return std::nullopt;
        v = (v & 0xFFFFFFFFu) | (v << 32);
    }
    if (v == 0 || v == ~0ULL) return std::nullopt;
    uint32_t esize = 64;
    while (esize > 2) {
        const uint32_t half = esize / 2;
        const uint64_t mask = (1ULL << half) - 1;
        if ((v & mask) != ((v >> half) & mask)) break;
        esize = half;
    }
    const uint64_t mask = esize == 64 ? ~0ULL : (1ULL << esize) - 1;
    const uint64_t elem = v & mask;
    const uint32_t ones = static_cast<uint32_t>(std::popcount(elem));
    const uint64_t run = (1ULL << ones) - 1;
    for (uint32_t r = 0; r < esize; ++r) {
        const uint64_t rot = r == 0 ? run : ((run >> r) | (run << (esize - r))) & mask;
        if (rot != elem) continue;
        const uint32_t n = esize == 64 ? 1 : 0;
        const uint32_t imms = ((~(esize * 2 - 1)) & 0x3Fu) | (ones - 1);
        return (n << 12) | (r << 6) | imms;
    }
    return std::nullopt;
}

struct MemOperand {
    Reg base;
    int64_t offset = 0;
    std::optional<Reg> index;
    bool shifted = false;
    bool preIndex = false;
};

struct Statement {
    int line = 0;
    uint64_t address = 0;
    std::string mnemonic;
    std::vector<std::string> ops;
};

class Assembler {
public:
    AssembleResult run(const std::string& source) {
        AssembleResult res{};
        int line = 0;
        try {
            std::istringstream iss(source);
            std::string raw;
            while (std::getline(iss, raw)) {
                ++line;
                scan(raw, line);
            }
            for (const auto& st : statements_) {
                line = st.line;
                cur_ = &st;
                encodeStatement();
            }
        } catch (const AsmError& e) {
            res.errorMessage = "Line " + std::to_string(line) + ": " + e.what();
            return res;
        }
        while (bytes_.size() % 4) bytes_.push_back(0);
        res.machineCode.resize(bytes_.size() / 4);
        if (!bytes_.empty()) std::memcpy(res.machineCode.data(), bytes_.data(), bytes_.size());
        res.ok = true;
        return res;
    }

private:
    static constexpr uint64_t kMaxBytes = 1024 * 1024;
    std::vector<Statement> statements_;
    std::unordered_map<std::string, uint64_t> labels_;
    std::vector<uint8_t> bytes_;
    uint64_t address_ = 0;
    const Statement* cur_ = nullptr;

    // ---- pass 1: labels and sizes -------------------------------------------------
    void scan(const std::string& raw, int lineNum) {
        std::string line = trim(stripComment(raw));
        while (!line.empty()) {
            size_t i = 0;
            while (i < line.size() && (std::isalnum(static_cast<unsigned char>(line[i])) || std::strchr("_.$", line[i]))) ++i;
            size_t j = i;
            while (j < line.size() && std::isspace(static_cast<unsigned char>(line[j]))) ++j;
            if (j >= line.size() || line[j] != ':') break;
            if (i == 0) throw AsmError("empty label");
            const std::string lbl = line.substr(0, i);
            if (!labels_.emplace(lbl, address_).second) throw AsmError("label '" + lbl + "' is defined twice");
            line = trim(line.substr(j + 1));
        }
        if (line.empty()) return;

        size_t sp = 0;
        while (sp < line.size() && !std::isspace(static_cast<unsigned char>(line[sp]))) ++sp;
        Statement st;
        st.line = lineNum;
        st.address = address_;
        st.mnemonic = toUpper(line.substr(0, sp));
        st.ops = splitOperands(trim(line.substr(sp)));
        address_ += sizeOf(st);
        if (address_ > kMaxBytes) throw AsmError("program is larger than 1 MiB");
        statements_.push_back(std::move(st));
    }

    uint64_t sizeOf(const Statement& st) const {
        if (st.mnemonic[0] != '.') {
            if (st.address % 4) throw AsmError("instruction is not 4-byte aligned; add .align 2 before its label");
            return 4;
        }
        const uint64_t n = st.ops.size();
        if (n == 0) throw AsmError(st.mnemonic + " needs an operand");
        if (st.mnemonic == ".BYTE") return n;
        if (st.mnemonic == ".WORD" || st.mnemonic == ".LONG") return n * 4;
        if (st.mnemonic == ".QUAD") return n * 8;
        if (st.mnemonic == ".ASCII" || st.mnemonic == ".ASCIZ" || st.mnemonic == ".STRING") {
            uint64_t total = 0;
            for (const auto& o : st.ops) total += parseString(o).size() + (st.mnemonic == ".ASCII" ? 0 : 1);
            return total;
        }
        if (st.mnemonic == ".SPACE" || st.mnemonic == ".ZERO") {
            auto v = parseImm(st.ops[0]);
            if (n != 1 || !v || *v < 0 || static_cast<uint64_t>(*v) > kMaxBytes) throw AsmError(st.mnemonic + " expects a size in bytes");
            return static_cast<uint64_t>(*v);
        }
        if (st.mnemonic == ".ALIGN" || st.mnemonic == ".P2ALIGN") {
            auto v = parseImm(st.ops[0]);
            if (n != 1 || !v || *v < 0 || *v > 12) throw AsmError(st.mnemonic + " expects a power of two exponent, 0-12");
            const uint64_t a = 1ULL << *v;
            return (a - st.address % a) % a;
        }
        throw AsmError("unknown directive '" + st.mnemonic + "'");
    }

    // ---- operand helpers ----------------------------------------------------------
    const std::string& op(size_t i) const { return cur_->ops[i]; }
    size_t count() const { return cur_->ops.size(); }

    [[noreturn]] void usage(const char* form) const { throw AsmError(cur_->mnemonic + " expects " + form); }

    Reg need(size_t i, bool allowSp = false) const {
        if (i >= count()) throw AsmError(cur_->mnemonic + ": missing operand");
        auto r = parseReg(op(i));
        if (!r) throw AsmError(cur_->mnemonic + ": '" + op(i) + "' is not a register");
        if (r->isSp && !allowSp) throw AsmError(cur_->mnemonic + ": SP is not allowed here");
        return *r;
    }

    void sameWidth(const Reg& a, const Reg& b) const {
        if (a.sf != b.sf) throw AsmError(cur_->mnemonic + ": cannot mix X and W registers");
    }

    int64_t immRange(size_t i, int64_t lo, int64_t hi) const {
        if (i >= count()) throw AsmError(cur_->mnemonic + ": missing immediate");
        auto v = parseImm(op(i));
        if (!v) throw AsmError(cur_->mnemonic + ": '" + op(i) + "' is not an immediate");
        if (*v < lo || *v > hi)
            throw AsmError(cur_->mnemonic + ": immediate must be " + std::to_string(lo) + " to " + std::to_string(hi));
        return *v;
    }

    int64_t labelDelta(size_t i) const {
        if (i >= count()) throw AsmError(cur_->mnemonic + ": missing label");
        auto it = labels_.find(op(i));
        if (it == labels_.end()) throw AsmError(cur_->mnemonic + ": unknown label '" + op(i) + "'");
        return static_cast<int64_t>(it->second) - static_cast<int64_t>(cur_->address);
    }

    uint32_t branchField(size_t i, unsigned bits) const {
        const int64_t d = labelDelta(i);
        if (d % 4) throw AsmError(cur_->mnemonic + ": label '" + op(i) + "' is not 4-byte aligned");
        const int64_t lim = int64_t{1} << (bits - 1);
        if (d / 4 < -lim || d / 4 >= lim) throw AsmError(cur_->mnemonic + ": label '" + op(i) + "' is out of range");
        return static_cast<uint32_t>(d / 4) & ((1u << bits) - 1);
    }

    // Parses an optional trailing "LSL #n" style operand into {type, amount}.
    std::pair<uint32_t, uint32_t> shiftOperand(size_t i, bool sf, bool allowRor) const {
        if (i >= count()) return {0, 0};
        const std::string t = toUpper(op(i));
        uint32_t type;
        if (t.rfind("LSL", 0) == 0) type = 0;
        else if (t.rfind("LSR", 0) == 0) type = 1;
        else if (t.rfind("ASR", 0) == 0) type = 2;
        else if (allowRor && t.rfind("ROR", 0) == 0) type = 3;
        else throw AsmError(cur_->mnemonic + ": unknown shift '" + op(i) + "'");
        auto v = parseImm(t.substr(3));
        if (!v || *v < 0 || *v > (sf ? 63 : 31)) throw AsmError(cur_->mnemonic + ": shift amount out of range");
        return {type, static_cast<uint32_t>(*v)};
    }

    MemOperand mem(size_t i) const {
        if (i >= count()) throw AsmError(cur_->mnemonic + ": missing memory operand");
        std::string t = trim(op(i));
        MemOperand m;
        if (!t.empty() && t.back() == '!') { m.preIndex = true; t = trim(t.substr(0, t.size() - 1)); }
        if (t.size() < 3 || t.front() != '[' || t.back() != ']') throw AsmError(cur_->mnemonic + ": expected [Xn] or [Xn, #imm]");
        const auto parts = splitOperands(t.substr(1, t.size() - 2));
        auto base = parts.empty() ? std::nullopt : parseReg(parts[0]);
        if (!base || !base->sf || (base->num == 31 && !base->isSp)) throw AsmError(cur_->mnemonic + ": base must be an X register or SP");
        m.base = *base;
        if (parts.size() == 1) {
            if (m.preIndex) throw AsmError(cur_->mnemonic + ": pre-index needs an offset");
            return m;
        }
        if (auto idx = parseReg(parts[1])) {
            if (!idx->sf || idx->isSp || m.preIndex) throw AsmError(cur_->mnemonic + ": index must be an X register");
            m.index = *idx;
            if (parts.size() == 3) {
                const std::string s = toUpper(parts[2]);
                auto amount = s.rfind("LSL", 0) == 0 ? parseImm(s.substr(3)) : std::nullopt;
                if (!amount) throw AsmError(cur_->mnemonic + ": expected LSL #n");
                m.offset = *amount;
                m.shifted = true;
            } else if (parts.size() > 3) throw AsmError(cur_->mnemonic + ": too many address parts");
            return m;
        }
        auto off = parseImm(parts[1]);
        if (!off || parts.size() != 2) throw AsmError(cur_->mnemonic + ": bad address offset '" + parts[1] + "'");
        m.offset = *off;
        return m;
    }

    // ---- pass 2 -------------------------------------------------------------------
    void emitBytes(uint64_t v, int n) { for (int i = 0; i < n; ++i) bytes_.push_back(static_cast<uint8_t>(v >> (8 * i))); }

    void encodeStatement() {
        const std::string& m = cur_->mnemonic;
        if (m[0] != '.') { emitBytes(encode(), 4); return; }
        if (m == ".ASCII" || m == ".ASCIZ" || m == ".STRING") {
            for (const auto& o : cur_->ops) {
                const std::string s = parseString(o);
                bytes_.insert(bytes_.end(), s.begin(), s.end());
                if (m != ".ASCII") bytes_.push_back(0);
            }
            return;
        }
        if (m == ".BYTE" || m == ".WORD" || m == ".LONG" || m == ".QUAD") {
            const int size = m == ".BYTE" ? 1 : m == ".QUAD" ? 8 : 4;
            for (const auto& o : cur_->ops) {
                auto v = parseImm(o);
                if (!v) throw AsmError(m + ": '" + o + "' is not a number");
                if (size < 8 && (*v < -(int64_t{1} << (size * 8 - 1)) || *v >= (int64_t{1} << (size * 8))))
                    throw AsmError(m + ": " + o + " does not fit");
                emitBytes(static_cast<uint64_t>(*v), size);
            }
            return;
        }
        // .SPACE/.ZERO/.ALIGN: zero bytes, but pad with NOPs when aligning between instructions
        uint64_t n = sizeOf(*cur_);
        const bool align = m == ".ALIGN" || m == ".P2ALIGN";
        while (align && n % 4) { bytes_.push_back(0); --n; }
        for (; align && n >= 4; n -= 4) emitBytes(0xD503201Fu, 4);
        bytes_.insert(bytes_.end(), n, 0);
    }

    static uint32_t sfBit(bool sf) { return sf ? 0x80000000u : 0; }

    void exactly(size_t n, const char* form) const { if (count() != n) usage(form); }

    uint32_t addSub(bool sub, bool flags, const Reg& d, const Reg& n, size_t third) const {
        const uint32_t base = sfBit(n.sf) | (sub ? 0x40000000u : 0) | (flags ? 0x20000000u : 0) | (n.num << 5) | d.num;
        if (third >= count()) throw AsmError(cur_->mnemonic + ": missing operand");
        if (auto m = parseReg(op(third))) {
            if (m->isSp) throw AsmError(cur_->mnemonic + ": SP cannot be the last operand");
            sameWidth(n, *m);
            const auto [type, amount] = shiftOperand(third + 1, n.sf, false);
            if (count() > third + 2) throw AsmError(cur_->mnemonic + ": too many operands");
            if (d.isSp || n.isSp) {  // SP needs the extended-register form (UXTX/UXTW)
                if (type != 0 || amount > 4) throw AsmError(cur_->mnemonic + ": only LSL #0-4 works with SP");
                return base | 0x0B200000u | (m->num << 16) | ((n.sf ? 3u : 2u) << 13) | (amount << 10);
            }
            return base | 0x0B000000u | (type << 22) | (m->num << 16) | (amount << 10);
        }
        if ((n.num == 31 && !n.isSp) || (!flags && d.num == 31 && !d.isSp)) throw AsmError(cur_->mnemonic + ": XZR is not allowed with an immediate");
        auto v = parseImm(op(third));
        if (!v) throw AsmError(cur_->mnemonic + ": '" + op(third) + "' is not a register or immediate");
        uint64_t imm = static_cast<uint64_t>(*v);
        uint32_t opBits = base;
        if (*v < 0) { imm = 0 - imm; opBits ^= 0x40000000u; }  // ADD #-4 is SUB #4
        uint32_t sh = 0;
        if (count() > third + 1) {
            const auto [type, amount] = shiftOperand(third + 1, true, false);
            if (type != 0 || (amount != 0 && amount != 12) || count() > third + 2) throw AsmError(cur_->mnemonic + ": only LSL #0 or #12 is allowed");
            sh = amount == 12;
        } else if (imm > 0xFFF && (imm & 0xFFF) == 0) {
            imm >>= 12;
            sh = 1;
        }
        if (imm > 0xFFF) throw AsmError(cur_->mnemonic + ": immediate must fit 12 bits, optionally shifted by 12");
        return opBits | 0x11000000u | (sh << 22) | (static_cast<uint32_t>(imm) << 10);
    }

    uint32_t logical(uint32_t opc, bool invert, const Reg& d, const Reg& n, size_t third) const {
        sameWidth(d, n);
        if (third >= count()) throw AsmError(cur_->mnemonic + ": missing operand");
        const uint32_t base = sfBit(n.sf) | (opc << 29) | (n.num << 5) | d.num;
        if (n.isSp) throw AsmError(cur_->mnemonic + ": SP is not allowed here");
        if (auto m = parseReg(op(third))) {
            if (m->isSp || d.isSp) throw AsmError(cur_->mnemonic + ": SP is not allowed here");
            sameWidth(n, *m);
            const auto [type, amount] = shiftOperand(third + 1, n.sf, true);
            if (count() > third + 2) throw AsmError(cur_->mnemonic + ": too many operands");
            return base | 0x0A000000u | (type << 22) | (invert ? 0x200000u : 0) | (m->num << 16) | (amount << 10);
        }
        if (opc != 3 && d.num == 31 && !d.isSp) throw AsmError(cur_->mnemonic + ": XZR cannot be the destination here");
        auto v = parseImm(op(third));
        if (!v || count() > third + 1) throw AsmError(cur_->mnemonic + ": '" + op(third) + "' is not a register or immediate");
        const auto enc = encodeBitmask(static_cast<uint64_t>(invert ? ~*v : *v), n.sf);
        if (!enc) throw AsmError(cur_->mnemonic + ": " + op(third) + " is not a valid bitmask immediate");
        return base | 0x12000000u | (*enc << 10);
    }

    uint32_t moveImmediate(const Reg& d, uint64_t v) const {
        const int halves = d.sf ? 4 : 2;
        if (!d.sf) {
            if (v >> 32 && (v >> 32 != 0xFFFFFFFFu || !(v & 0x80000000u))) throw AsmError("MOV: immediate does not fit a W register");
            v &= 0xFFFFFFFFu;
        }
        const uint64_t inv = d.sf ? ~v : (~v & 0xFFFFFFFFu);
        for (int neg = 0; neg < 2; ++neg) {
            const uint64_t x = neg ? inv : v;
            for (int hw = 0; hw < halves; ++hw) {
                if ((x & ~(0xFFFFULL << (hw * 16))) != 0) continue;
                return sfBit(d.sf) | (neg ? 0x12800000u : 0x52800000u) | (static_cast<uint32_t>(hw) << 21) |
                       (static_cast<uint32_t>((x >> (hw * 16)) & 0xFFFFu) << 5) | d.num;
            }
        }
        if (auto enc = encodeBitmask(v, d.sf)) return sfBit(d.sf) | 0x32000000u | (*enc << 10) | (31u << 5) | d.num;
        throw AsmError("MOV: immediate needs more than one instruction; use MOVZ and MOVK");
    }

    uint32_t bitfield(uint32_t opc, const Reg& d, const Reg& n, uint32_t immr, uint32_t imms) const {
        sameWidth(d, n);
        return sfBit(d.sf) | (opc << 29) | 0x13000000u | (d.sf ? 0x400000u : 0) | (immr << 16) | (imms << 10) | (n.num << 5) | d.num;
    }

    uint32_t loadStore(uint32_t size, uint32_t opc) const {
        const Reg t = need(0);
        const MemOperand m = mem(1);
        if ((count() == 3 || m.preIndex) && t.num == m.base.num && t.num != 31)
            throw AsmError(cur_->mnemonic + ": the base register is updated, so it cannot also be the data register");
        const uint32_t base = (size << 30) | (opc << 22) | (m.base.num << 5) | t.num;
        if (count() == 3) {  // post-index
            if (m.index || m.offset || m.preIndex) throw AsmError(cur_->mnemonic + ": post-index base must be plain [Xn]");
            const int64_t imm = immRange(2, -256, 255);
            return base | 0x38000400u | ((static_cast<uint32_t>(imm) & 0x1FFu) << 12);
        }
        if (count() != 2) usage("Rt, [Xn, #imm]");
        if (m.index) {
            if (m.shifted && m.offset != 0 && m.offset != static_cast<int64_t>(size)) throw AsmError(cur_->mnemonic + ": shift must be 0 or " + std::to_string(size));
            const uint32_t s = m.shifted && m.offset != 0;
            return base | 0x38206800u | (m.index->num << 16) | (s << 12);
        }
        if (m.preIndex) {
            if (m.offset < -256 || m.offset > 255) throw AsmError(cur_->mnemonic + ": pre-index offset must be -256 to 255");
            return base | 0x38000C00u | ((static_cast<uint32_t>(m.offset) & 0x1FFu) << 12);
        }
        const int64_t scale = int64_t{1} << size;
        if (m.offset >= 0 && m.offset % scale == 0 && m.offset / scale <= 0xFFF)
            return base | 0x39000000u | (static_cast<uint32_t>(m.offset / scale) << 10);
        if (m.offset >= -256 && m.offset <= 255) return base | 0x38000000u | ((static_cast<uint32_t>(m.offset) & 0x1FFu) << 12);
        throw AsmError(cur_->mnemonic + ": offset must be a multiple of " + std::to_string(scale) + " up to " +
                       std::to_string(scale * 0xFFF) + ", or -256 to 255");
    }

    uint32_t pair(bool load) const {
        if (count() != 3 && count() != 4) usage("Rt1, Rt2, [Xn, #imm]");
        const Reg a = need(0), b = need(1);
        sameWidth(a, b);
        MemOperand m = mem(2);
        if (load && a.num == b.num) throw AsmError("LDP: the two registers must differ");
        if ((count() == 4 || m.preIndex) && m.base.num != 31 && (a.num == m.base.num || b.num == m.base.num))
            throw AsmError(cur_->mnemonic + ": the base register is updated, so it cannot also be a data register");
        if (m.index) throw AsmError(cur_->mnemonic + ": register offsets are not available for pairs");
        const int64_t scale = a.sf ? 8 : 4;
        int64_t off = m.offset;
        uint32_t mode = m.preIndex ? 3 : 2;
        if (count() == 4) {
            if (m.offset || m.preIndex) throw AsmError(cur_->mnemonic + ": post-index base must be plain [Xn]");
            off = immRange(3, -64 * scale, 63 * scale);
            mode = 1;
        }
        if (off % scale || off < -64 * scale || off > 63 * scale)
            throw AsmError(cur_->mnemonic + ": offset must be a multiple of " + std::to_string(scale) + " from " +
                           std::to_string(-64 * scale) + " to " + std::to_string(63 * scale));
        return sfBit(a.sf) | 0x28000000u | (mode << 23) | (load ? 0x400000u : 0) |
               ((static_cast<uint32_t>(off / scale) & 0x7Fu) << 15) | (b.num << 10) | (m.base.num << 5) | a.num;
    }

    uint32_t condAt(size_t i) const {
        auto c = i < count() ? condCode(op(i)) : std::nullopt;
        if (!c) throw AsmError(cur_->mnemonic + ": expected a condition such as EQ or LT");
        return *c;
    }

    uint32_t condSelect(uint32_t kind, const Reg& d, const Reg& n, const Reg& m, uint32_t cond) const {
        sameWidth(d, n);
        sameWidth(d, m);
        return sfBit(d.sf) | ((kind & 2u) << 29) | 0x1A800000u | (m.num << 16) | (cond << 12) | ((kind & 1u) << 10) | (n.num << 5) | d.num;
    }

    uint32_t encode() const {
        const std::string& m = cur_->mnemonic;

        if (m == "NOP") { exactly(0, "no operands"); return 0xD503201Fu; }
        if (m == "SVC") { exactly(1, "#imm16"); return 0xD4000001u | (static_cast<uint32_t>(immRange(0, 0, 0xFFFF)) << 5); }
        if (m == "BRK") { exactly(1, "#imm16"); return 0xD4200000u | (static_cast<uint32_t>(immRange(0, 0, 0xFFFF)) << 5); }

        if (m == "RET" || m == "BR" || m == "BLR") {
            if (count() > 1 || (count() == 0 && m != "RET")) usage("Xn");
            Reg n{30, true, false};
            if (count() == 1) n = need(0);
            if (!n.sf) usage("an X register");
            return (m == "BR" ? 0xD61F0000u : m == "BLR" ? 0xD63F0000u : 0xD65F0000u) | (n.num << 5);
        }
        if (m == "B")  { exactly(1, "a label"); return 0x14000000u | branchField(0, 26); }
        if (m == "BL") { exactly(1, "a label"); return 0x94000000u | branchField(0, 26); }
        if (m.rfind("B.", 0) == 0) {
            exactly(1, "a label");
            auto c = condCode(m.substr(2));
            if (!c) throw AsmError("unsupported condition " + m.substr(2));
            return 0x54000000u | (branchField(0, 19) << 5) | *c;
        }
        if (m == "CBZ" || m == "CBNZ") {
            exactly(2, "Rt, label");
            const Reg t = need(0);
            return sfBit(t.sf) | (m == "CBNZ" ? 0x35000000u : 0x34000000u) | (branchField(1, 19) << 5) | t.num;
        }
        if (m == "TBZ" || m == "TBNZ") {
            exactly(3, "Rt, #bit, label");
            const Reg t = need(0);
            const uint32_t bit = static_cast<uint32_t>(immRange(1, 0, t.sf ? 63 : 31));
            return ((bit >> 5) << 31) | (m == "TBNZ" ? 0x37000000u : 0x36000000u) | ((bit & 31u) << 19) | (branchField(2, 14) << 5) | t.num;
        }
        if (m == "ADR") {
            exactly(2, "Xd, label");
            const Reg d = need(0);
            const int64_t delta = labelDelta(1);
            if (!d.sf) usage("an X register");
            if (delta < -(1 << 20) || delta >= (1 << 20)) throw AsmError("ADR: label is out of range");
            const uint32_t u = static_cast<uint32_t>(delta) & 0x1FFFFFu;
            return 0x10000000u | ((u & 3u) << 29) | ((u >> 2) << 5) | d.num;
        }

        if (m == "MOV") {
            exactly(2, "Rd, Rn or #imm");
            const Reg d = need(0, true);
            if (auto n = parseReg(op(1))) {
                sameWidth(d, *n);
                if (d.isSp || n->isSp) {
                    if ((d.num == 31 && !d.isSp) || (n->num == 31 && !n->isSp)) throw AsmError("MOV: cannot combine SP and XZR");
                    return sfBit(d.sf) | 0x11000000u | (n->num << 5) | d.num;
                }
                return sfBit(d.sf) | 0x2A000000u | (n->num << 16) | (31u << 5) | d.num;
            }
            auto v = parseImm(op(1));
            if (!v) throw AsmError("MOV: '" + op(1) + "' is not a register or immediate");
            if (d.isSp) throw AsmError("MOV: load the value into a register first, then move it to SP");
            return moveImmediate(d, static_cast<uint64_t>(*v));
        }
        if (m == "MOVZ" || m == "MOVN" || m == "MOVK") {
            if (count() != 2 && count() != 3) usage("Rd, #imm16 or Rd, #imm16, LSL #n");
            const Reg d = need(0);
            const uint32_t imm = static_cast<uint32_t>(immRange(1, 0, 0xFFFF));
            const auto [type, amount] = shiftOperand(2, d.sf, false);
            if (type != 0 || amount % 16) throw AsmError(m + ": shift must be LSL #0, #16, #32 or #48");
            const uint32_t opc = m == "MOVN" ? 0x12800000u : m == "MOVZ" ? 0x52800000u : 0x72800000u;
            return sfBit(d.sf) | opc | ((amount / 16) << 21) | (imm << 5) | d.num;
        }

        if (m == "ADD" || m == "SUB" || m == "ADDS" || m == "SUBS") {
            const bool flags = m.size() == 4;
            const Reg d = need(0, !flags), n = need(1, true);
            sameWidth(d, n);
            return addSub(m[0] == 'S', flags, d, n, 2);
        }
        if (m == "CMP" || m == "CMN") {
            const Reg n = need(0, true);
            return addSub(m == "CMP", true, Reg{31, n.sf, false}, n, 1);
        }
        if (m == "NEG" || m == "NEGS") {
            const Reg d = need(0);
            if (count() < 2 || !parseReg(op(1))) usage("Rd, Rm");
            return addSub(true, m == "NEGS", d, Reg{31, d.sf, false}, 1);
        }
        if (m == "ADC" || m == "ADCS" || m == "SBC" || m == "SBCS") {
            exactly(3, "Rd, Rn, Rm");
            const Reg d = need(0), n = need(1), r = need(2);
            sameWidth(d, n); sameWidth(d, r);
            return sfBit(d.sf) | (m[0] == 'S' ? 0x40000000u : 0) | (m.size() == 4 ? 0x20000000u : 0) | 0x1A000000u | (r.num << 16) | (n.num << 5) | d.num;
        }

        static const std::unordered_map<std::string, std::pair<uint32_t, bool>> logic = {
            {"AND", {0, false}}, {"ORR", {1, false}}, {"EOR", {2, false}}, {"ANDS", {3, false}},
            {"BIC", {0, true}},  {"ORN", {1, true}},  {"EON", {2, true}},  {"BICS", {3, true}}};
        if (auto it = logic.find(m); it != logic.end()) return logical(it->second.first, it->second.second, need(0, true), need(1), 2);
        if (m == "TST") { const Reg n = need(0); return logical(3, false, Reg{31, n.sf, false}, n, 1); }
        if (m == "MVN") {
            const Reg d = need(0);
            if (count() < 2 || !parseReg(op(1))) usage("Rd, Rm");
            return logical(1, true, d, Reg{31, d.sf, false}, 1);
        }

        if (m == "LSL" || m == "LSR" || m == "ASR" || m == "ROR") {
            exactly(3, "Rd, Rn, Rm or #imm");
            const Reg d = need(0), n = need(1);
            sameWidth(d, n);
            const uint32_t width = d.sf ? 64 : 32;
            if (auto r = parseReg(op(2))) {
                if (r->isSp) throw AsmError(m + ": SP is not allowed here");
                sameWidth(d, *r);
                const uint32_t kind = m == "LSL" ? 0 : m == "LSR" ? 1 : m == "ASR" ? 2 : 3;
                return sfBit(d.sf) | 0x1AC02000u | (r->num << 16) | (kind << 10) | (n.num << 5) | d.num;
            }
            const uint32_t s = static_cast<uint32_t>(immRange(2, 0, width - 1));
            if (m == "LSL") return bitfield(2, d, n, (width - s) % width, width - 1 - s);
            if (m == "LSR") return bitfield(2, d, n, s, width - 1);
            if (m == "ASR") return bitfield(0, d, n, s, width - 1);
            return sfBit(d.sf) | 0x13800000u | (d.sf ? 0x400000u : 0) | (n.num << 16) | (s << 10) | (n.num << 5) | d.num;
        }
        if (m == "UXTB" || m == "UXTH" || m == "SXTB" || m == "SXTH" || m == "SXTW") {
            exactly(2, "Rd, Wn");
            const Reg d = need(0);
            Reg n = need(1);
            n.sf = d.sf;
            if (m[0] == 'U' && d.sf) usage("W registers");
            if (m == "SXTW" && !d.sf) usage("an X destination");
            return bitfield(m[0] == 'U' ? 2 : 0, d, n, 0, m[3] == 'B' ? 7 : m[3] == 'H' ? 15 : 31);
        }

        if (m == "MUL" || m == "MNEG" || m == "MADD" || m == "MSUB") {
            const bool acc = m == "MADD" || m == "MSUB";
            exactly(acc ? 4 : 3, acc ? "Rd, Rn, Rm, Ra" : "Rd, Rn, Rm");
            const Reg d = need(0), n = need(1), r = need(2), a = acc ? need(3) : Reg{31, d.sf, false};
            sameWidth(d, n); sameWidth(d, r); sameWidth(d, a);
            const bool sub = m == "MSUB" || m == "MNEG";
            return sfBit(d.sf) | 0x1B000000u | (r.num << 16) | (sub ? 0x8000u : 0) | (a.num << 10) | (n.num << 5) | d.num;
        }
        if (m == "UMULH" || m == "SMULH") {
            exactly(3, "Xd, Xn, Xm");
            const Reg d = need(0), n = need(1), r = need(2);
            if (!d.sf || !n.sf || !r.sf) usage("X registers");
            return (m[0] == 'U' ? 0x9BC07C00u : 0x9B407C00u) | (r.num << 16) | (n.num << 5) | d.num;
        }
        if (m == "UDIV" || m == "SDIV") {
            exactly(3, "Rd, Rn, Rm");
            const Reg d = need(0), n = need(1), r = need(2);
            sameWidth(d, n); sameWidth(d, r);
            return sfBit(d.sf) | (m[0] == 'U' ? 0x1AC00800u : 0x1AC00C00u) | (r.num << 16) | (n.num << 5) | d.num;
        }
        if (m == "CLZ" || m == "CLS" || m == "RBIT" || m == "REV") {
            exactly(2, "Rd, Rn");
            const Reg d = need(0), n = need(1);
            sameWidth(d, n);
            const uint32_t opc = m == "CLZ" ? 4 : m == "CLS" ? 5 : m == "RBIT" ? 0 : d.sf ? 3 : 2;
            return sfBit(d.sf) | 0x5AC00000u | (opc << 10) | (n.num << 5) | d.num;
        }

        if (m == "CSEL" || m == "CSINC" || m == "CSINV" || m == "CSNEG") {
            exactly(4, "Rd, Rn, Rm, cond");
            return condSelect(m == "CSEL" ? 0 : m == "CSINC" ? 1 : m == "CSINV" ? 2 : 3, need(0), need(1), need(2), condAt(3));
        }
        if (m == "CSET" || m == "CSETM") {
            exactly(2, "Rd, cond");
            const Reg d = need(0), z{31, d.sf, false};
            const uint32_t c = condAt(1);
            if (c == 14) throw AsmError(m + ": AL is not allowed");
            return condSelect(m == "CSET" ? 1 : 2, d, z, z, c ^ 1u);
        }

        if (m == "STP") return pair(false);
        if (m == "LDP") return pair(true);
        if (m == "STR") return loadStore(need(0).sf ? 3 : 2, 0);
        if (m == "LDR") return loadStore(need(0).sf ? 3 : 2, 1);
        if (m == "STRB") return loadStore(0, 0);
        if (m == "LDRB") return loadStore(0, 1);
        if (m == "STRH") return loadStore(1, 0);
        if (m == "LDRH") return loadStore(1, 1);
        if (m == "LDRSB") return loadStore(0, need(0).sf ? 2 : 3);
        if (m == "LDRSH") return loadStore(1, need(0).sf ? 2 : 3);
        if (m == "LDRSW") { if (!need(0).sf) usage("an X register"); return loadStore(2, 2); }

        throw AsmError("unknown mnemonic '" + m + "'");
    }
};
} // namespace

AssembleResult assembleArm64Text(const std::string& source) {
    return Assembler{}.run(source);
}

} // namespace bosx::kernel::emu
