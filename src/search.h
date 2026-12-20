// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Quick-Search: case-insensitive fuzzy matching for the menu's search box. Pure, unit tested.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace vc {

// Score of `text` for `query`, higher is better; -1 when the query's letters (spaces ignored) do not all
// appear in `text` in order. Consecutive letters and letters at the start of a word score extra.
int FuzzyScore(std::string_view query, std::string_view text) noexcept;

// Indices of `texts` that match `query`, best first (equal scores keep their input order), at most `limit`.
// An empty (or all-space) query matches nothing.
std::vector<size_t> RankMatches(std::string_view query, const std::vector<std::string>& texts, size_t limit);

} // namespace vc
