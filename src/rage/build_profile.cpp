// SPDX-License-Identifier: GPL-3.0-or-later
#include "build_profile.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>

namespace vc::rage {

namespace {

std::string_view Trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Decimal or 0x / 0X hexadecimal. Rejects empty input, trailing junk and overflow.
bool ParseU32(std::string_view text, uint32_t& out) {
    const std::string_view t = Trim(text);
    if (t.empty()) {
        return false;
    }
    uint64_t value = 0u;
    uint64_t base = 10u;
    std::size_t i = 0u;
    if (t.size() > 2u && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        base = 16u;
        i = 2u;
    }
    for (; i < t.size(); ++i) {
        const char c = t[i];
        uint32_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint32_t>(c - '0');
        } else if (base == 16u && c >= 'a' && c <= 'f') {
            digit = static_cast<uint32_t>(c - 'a') + 10u;
        } else if (base == 16u && c >= 'A' && c <= 'F') {
            digit = static_cast<uint32_t>(c - 'A') + 10u;
        } else {
            return false;
        }
        value = value * base + digit;
        if (value > 0xFFFFFFFFull) {
            return false;
        }
    }
    if (base == 16u && t.size() == 2u) {
        return false;  // "0x" alone
    }
    out = static_cast<uint32_t>(value);
    return true;
}

// A prologue byte is written as two hex digits ("EC"), never as a decimal number.
bool ParseHexByte(std::string_view pair, uint8_t& out) {
    if (pair.size() != 2u) {
        return false;
    }
    uint32_t value = 0u;
    for (const char c : pair) {
        uint32_t digit = 0u;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint32_t>(c - 'a') + 10u;
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint32_t>(c - 'A') + 10u;
        } else {
            return false;
        }
        value = (value << 4) | digit;
    }
    out = static_cast<uint8_t>(value);
    return true;
}

bool ParsePrologue(std::string_view text, std::vector<uint8_t>& out, std::string& error) {
    out.clear();
    const std::string_view t = Trim(text);
    if (t.empty()) {
        return true;
    }
    std::size_t i = 0u;
    while (i < t.size()) {
        while (i < t.size() && std::isspace(static_cast<unsigned char>(t[i])) != 0) {
            ++i;
        }
        if (i >= t.size()) {
            break;
        }
        if (i + 2u > t.size()) {
            error = "prologue ends with a half byte";
            return false;
        }
        const std::string_view pair = t.substr(i, 2u);
        uint8_t byte = 0u;
        if (!ParseHexByte(pair, byte)) {
            error = "prologue has a byte that is not hexadecimal: '" + std::string(pair) + "'";
            return false;
        }
        out.push_back(byte);
        i += 2u;
    }
    if (out.empty()) {
        error = "prologue is empty";
        return false;
    }
    if (out.size() < 14u) {
        error = "prologue is shorter than 14 bytes (an inline hook needs at least 14)";
        return false;
    }
    if (out.size() > 32u) {
        error = "prologue is longer than 32 bytes";
        return false;
    }
    return true;
}

std::string HexByte(uint8_t value) {
    char buf[8]{};
    std::snprintf(buf, sizeof(buf), "%02X", value);
    return buf;
}

} // namespace

BuildProfile Builtin() {
    BuildProfile profile;
    profile.id = "builtin";
    profile.name = "Leonida 1.0.2.1 (validated)";
    profile.imageSize = 184995840u;
    profile.coffTimestamp = 0x6AF783D4u;
    profile.scriptTickRva = 0x03DE2550u;
    profile.prologue = { 0x41u, 0x57u, 0x41u, 0x56u, 0x41u, 0x55u, 0x41u, 0x54u, 0x56u, 0x57u,
                         0x55u, 0x53u, 0x48u, 0x81u, 0xECu, 0xD8u, 0x04u, 0x00u, 0x00u };
    profile.engineRoutines = true;
    profile.source = "built-in";
    return profile;
}

bool ParseProfile(std::string_view text,
                  std::string_view source,
                  std::string_view id,
                  BuildProfile& out,
                  std::string& error) {
    out = BuildProfile{};
    out.id = id.empty() ? std::string("profile") : std::string(id);
    out.source = std::string(source);
    error.clear();

    bool sawSize = false;
    bool sawTimestamp = false;
    bool sawTick = false;

    std::size_t start = 0u;
    std::size_t lineNumber = 0u;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        const std::string_view line =
            Trim(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        ++lineNumber;
        start = (end == std::string_view::npos) ? text.size() + 1u : end + 1u;
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            error = "line " + std::to_string(lineNumber) + " has no '='";
            return false;
        }
        const std::string key = Lower(Trim(line.substr(0u, eq)));
        std::string_view value = Trim(line.substr(eq + 1u));
        // Trailing comment after a value, so lines can be annotated.
        const std::size_t hash = value.find(" #");
        if (hash != std::string_view::npos) {
            value = Trim(value.substr(0u, hash));
        }

        if (key == "name") {
            out.name = std::string(value);
        } else if (key == "id") {
            if (!value.empty()) {
                out.id = std::string(value);
            }
        } else if (key == "image_size") {
            if (!ParseU32(value, out.imageSize)) {
                error = "image_size is not a 32-bit number: '" + std::string(value) + "'";
                return false;
            }
            sawSize = true;
        } else if (key == "coff_timestamp") {
            if (!ParseU32(value, out.coffTimestamp)) {
                error = "coff_timestamp is not a 32-bit number: '" + std::string(value) + "'";
                return false;
            }
            sawTimestamp = true;
        } else if (key == "script_tick_rva") {
            if (!ParseU32(value, out.scriptTickRva)) {
                error = "script_tick_rva is not a 32-bit number: '" + std::string(value) + "'";
                return false;
            }
            sawTick = true;
        } else if (key == "engine_routines") {
            out.engineRoutines = (value == "1" || Lower(value) == "true" || Lower(value) == "yes");
        } else if (key == "prologue") {
            if (!ParsePrologue(value, out.prologue, error)) {
                return false;
            }
        } else {
            error = "unknown key '" + key + "'";
            return false;
        }
    }

    if (!sawSize || out.imageSize == 0u) {
        error = "image_size is missing";
        return false;
    }
    if (!sawTimestamp || out.coffTimestamp == 0u) {
        error = "coff_timestamp is missing";
        return false;
    }
    if (!sawTick || out.scriptTickRva == 0u) {
        error = "script_tick_rva is missing";
        return false;
    }
    if (out.scriptTickRva >= out.imageSize) {
        error = "script_tick_rva is outside the image";
        return false;
    }
    if (out.name.empty()) {
        out.name = out.id;
    }
    return true;
}

std::string ProfileText(const BuildProfile& profile) {
    std::string out;
    out += "# Leonida Trainer build profile.\n";
    out += "# Drop it into profiles\\ next to LeonidaTrainer.asi (or into\n";
    out += "# %LOCALAPPDATA%\\Leonida Trainer\\profiles) and the trainer attaches to this build.\n";
    out += "# engine_routines = 1 only when the engine offsets in game_memory.cpp were verified.\n\n";
    out += "name = " + profile.name + "\n";
    out += "image_size = " + std::to_string(profile.imageSize) + "\n";
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "0x%08X", profile.coffTimestamp);
    out += "coff_timestamp = ";
    out += buf;
    out += "\n";
    std::snprintf(buf, sizeof(buf), "0x%08X", profile.scriptTickRva);
    out += "script_tick_rva = ";
    out += buf;
    out += "\n";
    out += "engine_routines = ";
    out += profile.engineRoutines ? "1" : "0";
    out += "\n";
    if (!profile.prologue.empty()) {
        out += "prologue =";
        for (const uint8_t byte : profile.prologue) {
            out += " " + HexByte(byte);
        }
        out += "\n";
    }
    return out;
}

std::vector<BuildProfile> LoadProfiles(const std::filesystem::path& dir, std::vector<std::string>* notes) {
    std::vector<BuildProfile> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return out;
    }

    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& path = it->path();
        if (path.extension() == L".profile" && it->is_regular_file(ec)) {
            files.push_back(path);
        }
    }
    std::sort(files.begin(), files.end());

    for (const std::filesystem::path& path : files) {
        std::ifstream in(path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in && text.empty()) {
            if (notes) {
                notes->push_back("could not read " + path.filename().string());
            }
            continue;
        }
        if (text.size() > 64u * 1024u) {
            if (notes) {
                notes->push_back(path.filename().string() + " is larger than 64 KB, skipped");
            }
            continue;
        }
        BuildProfile profile;
        std::string error;
        const std::string id = path.stem().string();
        if (!ParseProfile(text, path.string(), id, profile, error)) {
            if (notes) {
                notes->push_back(path.filename().string() + ": " + error);
            }
            continue;
        }
        out.push_back(std::move(profile));
    }
    return out;
}

const BuildProfile* MatchProfile(const std::vector<BuildProfile>& profiles,
                                 uint32_t imageSize,
                                 uint32_t coffTimestamp) noexcept {
    for (const BuildProfile& profile : profiles) {
        if (profile.imageSize == imageSize && profile.coffTimestamp == coffTimestamp) {
            return &profile;
        }
    }
    return nullptr;
}

} // namespace vc::rage
