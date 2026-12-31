// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <compare>
#include <hivedb/vectors.hpp>
#include <span>

namespace hivedb::vectors::detail {
using U = std::uint64_t;
using I = std::int64_t;
using Path = std::filesystem::path;
using Span = std::span<const Cell>;
constexpr U max_rows = 1'000'000, max_cells = 4'000'000, max_segments = 4096;
inline void require(bool ok, const char *message,
                    Errc code = Errc::invalid_input) {
  if (!ok)
    throw Error(code, message);
}
struct Sample {
  std::optional<I> exchange;
  std::vector<Cell> cells;
};
struct Segment {
  U file, epoch, generation, offset, base,
      count; // zero-based local and global offsets
  Digest root;
  std::vector<U> order; // global zero-based end positions in shape, coordinate,
                        // arrival order
};
struct State {
  Profile profile{};
  Digest pin{};
  U stream{}, fields{}, bytes{};
  std::vector<Sample> data;
  std::vector<Segment> segments;
  [[nodiscard]] U window() const {
    return profile.projection == Projection::ticks ? profile.width : 1;
  }
  [[nodiscard]] Span key(U end) const { return data[end + 1 - window()].cells; }
  [[nodiscard]] bool less(U a, U b) const;
  [[nodiscard]] Location locate(U offset) const;
};
inline I first(Span cells) {
  for (const auto &c : cells)
    if (c.value)
      return *c.value;
  return 0;
}
inline std::strong_ordering shape(Span a, Span b) {
  return std::lexicographical_compare_three_way(
      a.begin(), a.end(), b.begin(), b.end(), [](const Cell &x, const Cell &y) {
        if (auto cmp = x.position <=> y.position; cmp != 0)
          return cmp;
        return x.value.has_value() <=> y.value.has_value();
      });
}
inline bool State::less(U a, U b) const {
  const auto x = key(a), y = key(b);
  if (auto cmp = shape(x, y); cmp != 0)
    return cmp < 0;
  if (auto cmp = first(x) <=> first(y); cmp != 0)
    return cmp < 0;
  return a < b;
}
} // namespace hivedb::vectors::detail
