// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include <cmath>
#include <hivedb/records.hpp>
#include <numeric>

namespace hivedb::vectors {
namespace detail {
Location State::locate(U offset) const {
  const auto upper = std::upper_bound(
      segments.begin(), segments.end(), offset,
      [](U index, const Segment &segment) { return index < segment.base; });
  const auto &seg = *std::prev(upper);
  return {offset + 1, seg.file, seg.epoch, seg.offset + (offset - seg.base) + 1,
          seg.root};
}
} // namespace detail

namespace {
using namespace detail;
using Words = std::array<U, 3>;
U gap(I a, I b) { return a < b ? U(b) - U(a) : U(a) - U(b); }

// Base 2^32 products avoid compiler-specific extended integers. Even the
// maximum sparse support (2^20) times the largest square fits 148 bits.
void accumulate(Words &sum, U d, bool square) {
  U hi = 0, lo = d;
  if (square) {
    const U a = d >> 32, b = d & 0xffffffffULL;
    const auto ab = a * b;
    lo = b * b + (ab << 33);
    hi = a * a + (ab >> 31) + (lo < b * b);
  }
  sum[2] += lo;
  const U mid = hi + (sum[2] < lo);
  sum[1] += mid;
  sum[0] += sum[1] < mid;
}
double nominal(const Words &w) {
  return std::ldexp(static_cast<double>(w[0]), 128) +
         std::ldexp(static_cast<double>(w[1]), 64) + static_cast<double>(w[2]);
}
bool direction(std::vector<double> &v, Span point, bool centered) {
  const I anchor = centered ? first(point) : 0;
  v.clear();
  for (auto &cell : point)
    if (cell.value) {
      const auto value = *cell.value;
      const auto x = static_cast<double>(gap(value, anchor));
      v.push_back(value < anchor ? -x : x);
    }
  if (v.empty())
    return false;
  // Subtract the integer anchor before conversion so signed extremes do
  // not overflow and small changes on a high price plateau survive.
  const double mean =
      centered ? std::accumulate(v.begin(), v.end(), 0.0) / v.size() : 0;
  double sum = 0;
  for (auto &x : v) {
    x -= mean;
    sum += x * x;
  }
  if (!sum)
    return false;
  auto norm = std::sqrt(sum);
  for (auto &x : v)
    x /= norm;
  return true;
}

struct Winner {
  U end;
  Words exact{};
  double score{};
};
bool better(const Winner &a, const Winner &b) {
  if (a.exact != b.exact)
    return a.exact < b.exact;
  if (a.score != b.score)
    return a.score < b.score;
  return a.end < b.end;
}

Results search(const State &s, const Request &q, bool indexed) {
  require(q.limit && q.limit <= 4096, "invalid match count");
  require(q.known_through <= s.data.size(), "insufficient arrival coverage",
          Errc::stale_head);
  require(q.point.size() <= max_present_fields, "too many coordinates");
  const bool ticks = s.profile.projection == Projection::ticks;
  const bool integer =
      q.metric == Metric::manhattan || q.metric == Metric::euclidean;
  const bool centered = q.metric == Metric::normalized;
  require(integer || q.metric == Metric::cosine || centered, "invalid metric");
  require(!ticks || q.point.size() == s.window(), "wrong tick dimensions");
  U prior = 0, numeric = 0;
  for (const auto &c : q.point) {
    require(c.position > prior && c.position <= s.profile.width &&
                (!ticks || c.value),
            "invalid vector position or empty tick");
    prior = c.position;
    numeric += c.value.has_value();
  }
  require(numeric, "vector needs a numeric coordinate");
  std::vector<double> target, other;
  if (!integer)
    require(direction(target, q.point, centered), "undefined query direction");
  Results result{s.pin, s.stream, q.known_through, q.exchange_ns, 0, {}};
  std::vector<Winner> heap;
  heap.reserve(q.limit);
  std::vector<Cell> dense;
  if (ticks)
    dense.resize(s.window());
  const auto shape_key = Span(q.point).first(ticks ? 1 : q.point.size());

  // Return whether the candidate was visible and scored, even when it
  // could not displace a better result already in the heap.
  auto consider = [&](U end) {
    ++result.examined;
    if (end >= q.known_through)
      return false;
    const U begin = end + 1 - s.window();
    for (U j = begin; j <= end; ++j) {
      const auto &sample = s.data[j];
      if (!sample.exchange || *sample.exchange > q.exchange_ns)
        return false;
      if (ticks)
        dense[j - begin] = Cell{j - begin + 1, sample.cells.front().value};
    }
    const Span cells = ticks ? Span(dense) : Span(s.data[end].cells);
    if (!ticks && shape(cells, q.point) != 0)
      return false;

    Winner w{end};
    if (integer) {
      for (std::size_t i = 0; i < cells.size(); ++i)
        if (cells[i].value)
          accumulate(w.exact, gap(*cells[i].value, *q.point[i].value),
                     q.metric == Metric::euclidean);
    } else {
      if (!direction(other, cells, centered))
        return false;
      for (std::size_t i = 0; i < other.size(); ++i) {
        const double d = target[i] - other[i];
        w.score += d * d;
      }
      // Half the squared chord is cosine distance. Z-normalization scales
      // each centered unit vector to length sqrt(number of numeric cells).
      w.score = centered ? std::sqrt(numeric * w.score)
                         : std::min(2.0, w.score * 0.5);
    }
    if (heap.size() == q.limit) {
      if (!better(w, heap.front()))
        return true;
      std::pop_heap(heap.begin(), heap.end(), better);
      heap.pop_back();
    }
    heap.push_back(w);
    std::push_heap(heap.begin(), heap.end(), better);
    return true;
  };
  const auto optimal = [&] {
    return integer && heap.size() == q.limit && heap.front().exact == Words{};
  };
  if (!indexed) {
    for (U end = s.window() - 1; end < q.known_through; ++end)
      consider(end);
  } else
    for (const auto &seg : s.segments) {
      if (seg.base >= q.known_through)
        break;
      if (ticks && !seg.order.empty() &&
          first(s.key(seg.order.front())) == first(s.key(seg.order.back()))) {
        // Every tick window start occurs once. Equal coordinate extrema
        // therefore prove a constant run through the last start. Check
        // the remaining (at most W-1) prices before extending that run.
        // With all keys equal, order is chronological even across a seam.
        const auto last = seg.order.back();
        const auto stop = std::min(last + 1, q.known_through);
        const auto price = first(s.key(last));
        U prefix = last + 2 - s.window();
        while (prefix < stop && *s.data[prefix].cells.front().value == price)
          ++prefix;
        U end = seg.order.front();
        std::size_t visible = 0;
        while (end < prefix && end < stop && visible < q.limit && !optimal())
          visible += consider(end++);
        // At least K earlier visible copies dominate each skipped window.
        // A changed tail or a later segment may still improve the score.
        for (end = std::max(end, prefix); end < stop && !optimal(); ++end)
          consider(end);
        if (optimal())
          break;
        continue;
      }
      auto lo = std::lower_bound(
          seg.order.begin(), seg.order.end(), shape_key,
          [&](U id, Span key) { return shape(s.key(id), key) < 0; });
      auto hi =
          std::upper_bound(lo, seg.order.end(), shape_key, [&](Span key, U id) {
            return shape(key, s.key(id)) < 0;
          });
      if (!integer) {
        for (auto it = lo; it != hi; ++it)
          consider(*it);
        continue;
      }

      // A single coordinate lower-bounds L1 and squared L2. Walk out from
      // its insertion position and preserve ties, including hidden candidates.
      const auto pivot = first(q.point);
      auto right = std::lower_bound(
          lo, hi, pivot, [&](U id, I x) { return first(s.key(id)) < x; });
      auto left = right;
      // An exact L1/L2 match must have this first coordinate. Within its
      // shape and coordinate the index is ordered by global arrival, and
      // segments are chronological. Once k visible zeroes fill the heap,
      // no unvisited window can rank ahead of them. Angular scores lack
      // this property because different coordinates can be proportional.
      while (left != lo || right != hi) {
        const U r = right == hi ? UINT64_MAX : gap(first(s.key(*right)), pivot);
        if (r == 0) {
          consider(*right++);
          if (optimal())
            break;
          continue;
        }
        const U l = left == lo ? UINT64_MAX
                               : gap(first(s.key(*std::prev(left))), pivot);
        Words min{};
        accumulate(min, std::min(l, r), q.metric == Metric::euclidean);
        if (heap.size() == q.limit && min > heap.front().exact)
          break;
        if (right == hi || (left != lo && l < r))
          consider(*--left);
        else
          consider(*right++);
      }
      if (optimal())
        break;
    }
  std::sort_heap(heap.begin(), heap.end(), better);
  double unit = 1;
  for (U i = 0; i < s.profile.decimals; ++i)
    unit *= 10;
  for (auto &w : heap) {
    auto distance = w.score;
    if (integer) {
      distance = nominal(w.exact);
      if (q.metric == Metric::euclidean)
        distance = std::sqrt(distance);
      distance /= unit;
    }
    result.hits.push_back({s.locate(w.end + 1 - s.window()), s.locate(w.end),
                           distance,
                           integer ? std::optional(w.exact) : std::nullopt});
  }
  return result;
}
} // namespace
Results Index::nearest(const Request &q) const {
  return search(*state_, q, true);
}
Results Index::exhaustive(const Request &q) const {
  return search(*state_, q, false);
}
} // namespace hivedb::vectors
