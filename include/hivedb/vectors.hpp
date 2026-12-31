// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <hivedb/reader.hpp>
#include <memory>

namespace hivedb::vectors {
enum class Projection : std::uint64_t { ticks = 1, wide = 2 };
enum class Metric { manhattan, euclidean, cosine, normalized };
struct Profile {
  Projection projection;
  std::uint64_t width; // consecutive ticks or logical wide dimension
  std::uint64_t
      decimals; // values use the same fixed-point units as the capture
  bool operator==(const Profile &) const = default;
};
struct Cell {
  std::uint64_t position; // one-based, strictly increasing
  std::optional<std::int64_t>
      value; // empty payload. Omit the cell for missing.
};
struct Request {
  Metric metric;
  std::int64_t exchange_ns;
  std::uint64_t known_through; // inclusive global arrival
  std::size_t limit;
  std::vector<Cell> point;
};
struct Location {
  std::uint64_t global, file_id, epoch, local;
  Digest source_root;
  bool operator==(const Location &) const = default;
};
struct Hit {
  Location first, last;
  double distance;
  // Exact L1 or squared L2 in source units, most significant word first.
  // Empty for angular and normalized queries.
  std::optional<std::array<std::uint64_t, 3>> exact;
  bool operator==(const Hit &) const = default;
};
struct Results {
  Digest pin;
  std::uint64_t stream, known_through;
  std::int64_t exchange_ns;
  std::size_t examined; // candidate windows visited before visibility filtering
  std::vector<Hit> hits;
};

// Add a closed D02 file or its appended suffix. A previous pin names an
// immutable prefix, never a mutable "latest". Retain the returned pin
// independently.
[[nodiscard]] Digest extend(const std::filesystem::path &directory,
                            std::optional<Digest> previous, Profile profile,
                            const std::filesystem::path &capture,
                            std::uint64_t file_id, const Digest &source_root);

namespace detail {
struct State;
}
class Index {
public:
  Index(const std::filesystem::path &directory, const Digest &pin);
  [[nodiscard]] const Profile &profile() const & noexcept;
  const Profile &profile() const && = delete;
  [[nodiscard]] std::uint64_t rows() const noexcept;
  [[nodiscard]] Results nearest(const Request &) const;
  [[nodiscard]] Results exhaustive(const Request &) const;

private:
  std::shared_ptr<const detail::State> state_;
};
} // namespace hivedb::vectors
