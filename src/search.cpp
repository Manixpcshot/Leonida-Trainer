// SPDX-License-Identifier: GPL-3.0-or-later
#include "search.h"

#include <algorithm>

namespace vc {

namespace {

char Lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool IsWordChar(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Case-insensitive position of `needle` in `hay`, npos when absent. No allocation.
size_t FindNoCase(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || needle.size() > hay.size()) {
        return std::string_view::npos;
    }
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        size_t k = 0;
        while (k < needle.size() && Lower(hay[i + k]) == Lower(needle[k])) {
            ++k;
        }
        if (k == needle.size()) {
            return i;
        }
    }
    return std::string_view::npos;
}

} // namespace

int FuzzyScore(std::string_view query, std::string_view text) noexcept {
    int score = 0;
    bool any = false;
    size_t t = 0;
    size_t prevMatch = std::string_view::npos;
    for (const char qc : query) {
        if (qc == ' ') {
            continue;
        }
        const char q = Lower(qc);
        while (t < text.size() && Lower(text[t]) != q) {
            ++t;
        }
        if (t == text.size()) {
            return -1;
        }
        score += 1;
        if (prevMatch != std::string_view::npos && prevMatch + 1 == t) {
            score += 4;
        }
        if (t == 0 || !IsWordChar(text[t - 1])) {
            score += 6;
        }
        if (!any) {
            score -= static_cast<int>(std::min<size_t>(t, 12) / 3);  // a late first letter costs a little
        }
        any = true;
        prevMatch = t++;
    }
    if (!any) {
        return -1;
    }
    // The whole query as typed, in one piece, beats the same letters spread over several words.
    while (!query.empty() && query.front() == ' ') {
        query.remove_prefix(1);
    }
    while (!query.empty() && query.back() == ' ') {
        query.remove_suffix(1);
    }
    if (const size_t at = FindNoCase(text, query); at != std::string_view::npos) {
        score += 10 + (at == 0 ? 6 : 0);
    }
    return std::max(score, 0);
}

std::vector<size_t> RankMatches(std::string_view query, const std::vector<std::string>& texts, size_t limit) {
    std::vector<std::pair<int, size_t>> hits;
    for (size_t i = 0; i < texts.size(); ++i) {
        const int s = FuzzyScore(query, texts[i]);
        if (s >= 0) {
            hits.emplace_back(s, i);
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<size_t> out;
    for (size_t i = 0; i < hits.size() && i < limit; ++i) {
        out.push_back(hits[i].second);
    }
    return out;
}

} // namespace vc
