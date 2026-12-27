// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "Arm64Assembler.hpp"
#include <sstream>
#include <unordered_map>
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace bosx::kernel::emu {

namespace {
std::string trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string toUpper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool parseReg(const std::string& tok, uint32_t& outReg) {
    std::string t = toUpper(trim(tok));
    if (t == "SP" || t == "XZR" || t == "WZR") {
        outReg = 31;
        return true;
    }
    if (t == "FP") { outReg = 29; return true; }
    if (t == "LR") { outReg = 30; return true; }
    if (t.size() >= 2 && (t[0] == 'X' || t[0] == 'W')) {
        char* end = nullptr;
        long val = std::strtol(t.c_str() + 1, &end, 10);
        if (end && *end == '\0' && val >= 0 && val <= 30) {
            outReg = static_cast<uint32_t>(val);
            return true;
        }
    }
    return false;
}

bool parseImm(const std::string& tok, int64_t& outVal) {
    std::string t = trim(tok);
    if (!t.empty() && t[0] == '#') t = trim(t.substr(1));
    if (t.empty()) return false;
    char* end = nullptr;
    long long v = std::strtoll(t.c_str(), &end, 0);
    if (end && *end == '\0') {
        outVal = static_cast<int64_t>(v);
        return true;
    }
    return false;
}

std::vector<std::string> splitOperands(const std::string& rest) {
    std::vector<std::string> out;
    std::string cur;
    int bracketDepth = 0;
    for (char c : rest) {
        if (c == '[') bracketDepth++;
        else if (c == ']') bracketDepth--;
        if (c == ',' && bracketDepth == 0) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!trim(cur).empty()) out.push_back(trim(cur));
    return out;
}

bool parseMemOperand(const std::string& op, uint32_t& baseReg, uint64_t& offsetBytes) {
    std::string t = trim(op);
    if (t.size() < 3 || t.front() != '[' || t.back() != ']') return false;
    std::string inner = trim(t.substr(1, t.size() - 2));
    auto comma = inner.find(',');
    if (comma == std::string::npos) {
        offsetBytes = 0;
        return parseReg(inner, baseReg);
    }
    if (!parseReg(inner.substr(0, comma), baseReg)) return false;
    int64_t imm = 0;
    if (!parseImm(inner.substr(comma + 1), imm) || imm < 0) return false;
    offsetBytes = static_cast<uint64_t>(imm);
    return true;
}
} // namespace

AssembleResult assembleArm64Text(const std::string& source) {
    AssembleResult res{};
    std::istringstream iss(source);
    std::string rawLine;

    struct ParsedLine {
        int lineNum = 0;
        std::string mnemonic;
        std::vector<std::string> ops;
    };

    std::vector<ParsedLine> lines;
    std::unordered_map<std::string, size_t> labels;

    int lineNum = 0;
    while (std::getline(iss, rawLine)) {
        lineNum++;
        auto c1 = rawLine.find("//");
        if (c1 != std::string::npos) rawLine = rawLine.substr(0, c1);
        auto c2 = rawLine.find(';');
        if (c2 != std::string::npos) rawLine = rawLine.substr(0, c2);

        std::string line = trim(rawLine);
        if (line.empty()) continue;

        while (true) {
            auto colon = line.find(':');
            if (colon == std::string::npos) break;
            std::string lbl = trim(line.substr(0, colon));
            if (lbl.empty()) {
                res.errorMessage = "Line " + std::to_string(lineNum) + ": empty label";
                return res;
            }
            labels[lbl] = lines.size();
            line = trim(line.substr(colon + 1));
            if (line.empty()) break;
        }
        if (line.empty()) continue;

        size_t sp = 0;
        while (sp < line.size() && !std::isspace(static_cast<unsigned char>(line[sp]))) ++sp;
        std::string mnem = toUpper(line.substr(0, sp));
        std::string rest = (sp < line.size()) ? trim(line.substr(sp + 1)) : "";
        lines.push_back({lineNum, mnem, splitOperands(rest)});
    }

    for (size_t idx = 0; idx < lines.size(); ++idx) {
        const auto& ln = lines[idx];
        const auto& ops = ln.ops;
        uint32_t r0 = 0, r1 = 0, r2 = 0;
        int64_t imm = 0;

        if (ln.mnemonic == "NOP") {
            res.machineCode.push_back(0xD503201Fu);
        } else if (ln.mnemonic == "RET") {
            res.machineCode.push_back(0xD65F03C0u);
        } else if (ln.mnemonic == "SVC") {
            if (ops.size() != 1 || !parseImm(ops[0], imm)) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": SVC expects #imm16";
                return res;
            }
            res.machineCode.push_back(0xD4000001u | ((static_cast<uint32_t>(imm) & 0xFFFFu) << 5));
        } else if (ln.mnemonic == "MOVZ" || ln.mnemonic == "MOV") {
            if (ops.size() != 2 || !parseReg(ops[0], r0) || !parseImm(ops[1], imm)) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": MOVZ expects Xd, #imm16";
                return res;
            }
            res.machineCode.push_back(0xD2800000u | ((static_cast<uint32_t>(imm) & 0xFFFFu) << 5) | r0);
        } else if (ln.mnemonic == "ADD" || ln.mnemonic == "SUB") {
            bool isSub = (ln.mnemonic == "SUB");
            if (ops.size() != 3 || !parseReg(ops[0], r0) || !parseReg(ops[1], r1)) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": ADD/SUB expects Xd, Xn, Xm|#imm12";
                return res;
            }
            if (parseReg(ops[2], r2)) {
                uint32_t base = isSub ? 0xCB000000u : 0x8B000000u;
                res.machineCode.push_back(base | (r2 << 16) | (r1 << 5) | r0);
            } else if (parseImm(ops[2], imm) && imm >= 0 && imm <= 0xFFF) {
                uint32_t base = isSub ? 0xD1000000u : 0x91000000u;
                res.machineCode.push_back(base | (static_cast<uint32_t>(imm) << 10) | (r1 << 5) | r0);
            } else {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": invalid 3rd operand for ADD/SUB";
                return res;
            }
        } else if (ln.mnemonic == "CMP") {
            if (ops.size() != 2 || !parseReg(ops[0], r0) || !parseImm(ops[1], imm) || imm < 0 || imm > 0xFFF) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": CMP expects Xn, #imm12";
                return res;
            }
            res.machineCode.push_back(0xF100001Fu | (static_cast<uint32_t>(imm) << 10) | (r0 << 5));
        }
        else if (ln.mnemonic.rfind("B.", 0) == 0) {
            std::string cc = ln.mnemonic.substr(2);
            uint32_t condCode = 0xE;
            if (cc == "EQ") condCode = 0x0;
            else if (cc == "NE") condCode = 0x1;
            else if (cc == "GE") condCode = 0xA;
            else if (cc == "LT") condCode = 0xB;
            else if (cc == "GT") condCode = 0xC;
            else if (cc == "LE") condCode = 0xD;
            else {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": unsupported condition " + cc;
                return res;
            }
            if (ops.size() != 1 || labels.find(ops[0]) == labels.end()) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": unknown branch label";
                return res;
            }
            int32_t insnDelta = static_cast<int32_t>(labels[ops[0]]) - static_cast<int32_t>(idx);
            uint32_t imm19 = static_cast<uint32_t>(insnDelta) & 0x7FFFFu;
            res.machineCode.push_back(0x54000000u | (imm19 << 5) | condCode);
        } else if (ln.mnemonic == "CBZ" || ln.mnemonic == "CBNZ") {
            if (ops.size() != 2 || !parseReg(ops[0], r0) || labels.find(ops[1]) == labels.end()) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": CBZ/CBNZ expects Xt, label";
                return res;
            }
            int32_t insnDelta = static_cast<int32_t>(labels[ops[1]]) - static_cast<int32_t>(idx);
            uint32_t imm19 = static_cast<uint32_t>(insnDelta) & 0x7FFFFu;
            uint32_t base = (ln.mnemonic == "CBNZ") ? 0xB5000000u : 0xB4000000u;
            res.machineCode.push_back(base | (imm19 << 5) | r0);
        } else if (ln.mnemonic == "STR" || ln.mnemonic == "LDR") {
            uint64_t offBytes = 0;
            if (ops.size() != 2 || !parseReg(ops[0], r0) || !parseMemOperand(ops[1], r1, offBytes) || (offBytes % 8) != 0) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": STR/LDR expects Xt, [Xn, #imm*8]";
                return res;
            }
            uint32_t base = (ln.mnemonic == "LDR") ? 0xF9400000u : 0xF9000000u;
            res.machineCode.push_back(base | ((static_cast<uint32_t>(offBytes / 8) & 0xFFFu) << 10) | (r1 << 5) | r0);
        } else if (ln.mnemonic == "BL") {
            if (ops.size() != 1 || labels.find(ops[0]) == labels.end()) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": BL expects a valid label";
                return res;
            }
            int32_t insnDelta = static_cast<int32_t>(labels[ops[0]]) - static_cast<int32_t>(idx);
            uint32_t imm26 = static_cast<uint32_t>(insnDelta) & 0x03FFFFFFu;
            res.machineCode.push_back(0x94000000u | imm26);
        } else if (ln.mnemonic == "ADR") {
            if (ops.size() != 2 || !parseReg(ops[0], r0) || labels.find(ops[1]) == labels.end()) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": ADR expects Xd, label";
                return res;
            }
            int32_t byteDelta = (static_cast<int32_t>(labels[ops[1]]) - static_cast<int32_t>(idx)) * 4;
            uint32_t u = static_cast<uint32_t>(byteDelta) & 0x1FFFFFu;
            uint32_t immlo = u & 0x3u;
            uint32_t immhi = (u >> 2) & 0x7FFFFu;
            res.machineCode.push_back(0x10000000u | (immlo << 29) | (immhi << 5) | r0);
        } else if (ln.mnemonic == "STRB" || ln.mnemonic == "LDRB") {
            uint64_t offBytes = 0;
            if (ops.size() != 2 || !parseReg(ops[0], r0) || !parseMemOperand(ops[1], r1, offBytes)) {
                res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": STRB/LDRB expects Wt, [Xn, #imm12]";
                return res;
            }
            uint32_t base = (ln.mnemonic == "LDRB") ? 0x39400000u : 0x39000000u;
            res.machineCode.push_back(base | ((static_cast<uint32_t>(offBytes) & 0xFFFu) << 10) | (r1 << 5) | r0);
        } else {
            res.errorMessage = "Line " + std::to_string(ln.lineNum) + ": unknown mnemonic '" + ln.mnemonic + "'";
            return res;
        }
    }

    res.ok = true;
    return res;
}

} // namespace bosx::kernel::emu
