// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include "directory.hpp"
#include "internal.hpp"
#include <bit>
#include <blake3.h>
#include <charconv>
#include <cstdlib>
#include <fcntl.h>
#include <hivedb/closed_snapshot.hpp>
#include <hivedb/records.hpp>
#include <numeric>
#include <random>
#include <sys/stat.h>
#include <unistd.h>

namespace hivedb::vectors {
namespace {
using namespace detail;
using Bytes = std::vector<std::uint8_t>;
constexpr U magic = 0x315845444e495648ULL; // HVINDEX1
constexpr U total_bytes = 160ULL * 1024 * 1024;
void validate(Profile p) {
  require(
      p.decimals <= 18 && p.width &&
          ((p.projection == Projection::ticks && p.width <= 64) ||
           (p.projection == Projection::wide && p.width <= max_logical_width)),
      "invalid vector profile");
}
void valid(bool yes) { require(yes, "invalid vector index", Errc::corrupt); }
void io(bool yes) { require(yes, "vector index I/O failed", Errc::io); }
Digest digest(const Bytes &b) {
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, b.data(), b.size());
  Digest d;
  blake3_hasher_finalize(&h, d.data(), d.size());
  return d;
}
void put(Bytes &b, U x) {
  for (unsigned i = 0; i < 8; ++i)
    b.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}
void put(Bytes &b, const Digest &d) { b.insert(b.end(), d.begin(), d.end()); }
void put_optional(Bytes &b, std::optional<I> x) {
  put(b, x.has_value());
  put(b, static_cast<U>(x.value_or(0)));
}
struct Cursor {
  std::span<const std::uint8_t> b;
  U number() {
    valid(b.size() >= 8);
    U value = 0;
    for (unsigned i = 0; i < 8; ++i)
      value |= U(b[i]) << (8 * i);
    b = b.subspan(8);
    return value;
  }
  Digest hash() {
    Digest value;
    valid(b.size() >= value.size());
    std::copy_n(b.begin(), value.size(), value.begin());
    b = b.subspan(value.size());
    return value;
  }
  std::optional<I> optional() {
    const U present = number(), value = number();
    valid(present == 1 || (!present && !value));
    if (!present)
      return {};
    return std::bit_cast<I>(value);
  }
};
struct Fd {
  int n;
  explicit Fd(int fd) : n(fd) {}
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
  ~Fd() {
    if (n >= 0)
      ::close(n);
  }
};
struct Temp {
  int parent;
  std::string name;
  ~Temp() {
    if (!name.empty())
      ::unlinkat(parent, name.c_str(), 0);
  }
};
std::string filename(const Digest &pin) {
  return hex(pin) + ".hvx";
}
Bytes load(int dir, const Digest &pin, U remaining) {
  const Fd fd{::openat(dir, filename(pin).c_str(),
                       O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
  struct stat st{};
  io(fd.n >= 0 && ::fstat(fd.n, &st) == 0 && S_ISREG(st.st_mode));
  valid(st.st_size > 0 && static_cast<U>(st.st_size) <= remaining);
  Bytes bytes(st.st_size);
  for (std::size_t at = 0; at < bytes.size();) {
    const auto n = ::read(fd.n, bytes.data() + at, bytes.size() - at);
    if (n < 0 && errno == EINTR)
      continue;
    io(n > 0);
    at += static_cast<std::size_t>(n);
  }
  std::uint8_t extra;
  valid(::read(fd.n, &extra, 1) == 0 && digest(bytes) == pin);
  return bytes;
}
Digest publish(int dir, const Bytes &bytes) {
  auto pin = digest(bytes);
  // Allocate a private sibling in the same directory used for the read.
  // Only a successful exclusive create grants permission to remove it.
  Fd fd{-1};
  Temp temp{dir, {}};
  std::random_device random;
  for (unsigned attempt = 0; attempt < 32; ++attempt) {
    auto name = ".hive-vector-" + std::to_string(random()) + "-" +
                std::to_string(random());
    fd.n = ::openat(dir, name.c_str(),
                    O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd.n >= 0) {
      temp.name = std::move(name);
      break;
    }
    io(errno == EEXIST);
  }
  io(fd.n >= 0);
  for (std::size_t at = 0; at < bytes.size();) {
    const auto n = ::write(fd.n, bytes.data() + at, bytes.size() - at);
    if (n < 0 && errno == EINTR)
      continue;
    io(n > 0);
    at += static_cast<std::size_t>(n);
  }
  io(::fsync(fd.n) == 0);
  // Concurrent deterministic publishers can reuse the very same immutable
  // object.
  if (::linkat(dir, temp.name.c_str(), dir, filename(pin).c_str(), 0) != 0) {
    io(errno == EEXIST);
    valid(load(dir, pin, total_bytes) == bytes);
  }
  io(::unlinkat(dir, temp.name.c_str(), 0) == 0);
  temp.name.clear();
  io(::fsync(dir) == 0);
  return pin;
}
U offset_for(const State &s, U file, U epoch, U generation) {
  if (s.segments.empty())
    return 0;
  const auto &last = s.segments.back();
  if (file == last.file) {
    require(epoch == last.epoch && generation > last.generation,
            "source regressed", Errc::stale_head);
    return last.offset + last.count;
  }
  require(
      epoch > last.epoch &&
          std::none_of(s.segments.begin(), s.segments.end(),
                       [file](const auto &old) { return old.file == file; }),
      "unexpected rotation", Errc::conflict);
  return 0;
}
U start(const State &s, U base) { return std::max(base, s.window() - 1); }
Bytes encode(const State &s, const Segment &seg) {
  Bytes b;
  put(b, magic);
  put(b, s.pin);
  put(b, static_cast<U>(s.profile.projection));
  put(b, s.profile.width);
  put(b, s.profile.decimals);
  put(b, s.stream);
  put(b, seg.file);
  put(b, seg.epoch);
  put(b, seg.generation);
  put(b, seg.root);
  put(b, seg.count);
  for (U i = seg.base; i < s.data.size(); ++i) {
    const auto &r = s.data[i];
    put_optional(b, r.exchange);
    put(b, r.cells.size());
    for (const auto &c : r.cells) {
      put(b, c.position);
      put_optional(b, c.value);
    }
  }
  for (auto i : seg.order)
    put(b, i);
  return b;
}
void append_segment(State &s, const Bytes &b) {
  Cursor in{b};
  valid(in.number() == magic && in.hash() == s.pin);
  const Profile profile{static_cast<Projection>(in.number()), in.number(),
                        in.number()};
  validate(profile);
  U stream = in.number();
  if (s.segments.empty()) {
    s.profile = profile;
    s.stream = stream;
  }
  valid(profile == s.profile && stream && stream == s.stream);
  const U file = in.number(), epoch = in.number(), generation = in.number();
  auto root = in.hash();
  const U count = in.number(), base = s.data.size();
  valid(file && epoch && generation && count && count <= max_rows - base &&
        root != Digest{});
  Segment seg{file, epoch, generation, offset_for(s, file, epoch, generation),
              base, count, root,       {}};
  const bool ticks = s.profile.projection == Projection::ticks;
  for (U i = 0; i < count; ++i) {
    Sample sample{in.optional(), {}};
    const auto n = in.number();
    valid(n <= max_present_fields && n <= max_cells - s.fields &&
          n <= in.b.size() / 24);
    valid(!ticks || (sample.exchange && n == 1));
    sample.cells.reserve(n);
    U prev = 0;
    for (U j = 0; j < n; ++j) {
      auto cell = Cell{in.number(), in.optional()};
      valid(cell.position > prev && cell.position <= profile.width);
      valid(!ticks || (cell.position == 1 && cell.value));
      sample.cells.push_back(cell);
      prev = cell.position;
    }
    s.fields += n;
    s.data.push_back(std::move(sample));
  }
  // A strictly sorted sequence of the correct length in this domain is a
  // permutation.
  const U lo = start(s, base);
  for (U i = lo; i < s.data.size(); ++i) {
    U id = in.number();
    valid(id >= lo && id < s.data.size() &&
          (seg.order.empty() || s.less(seg.order.back(), id)));
    seg.order.push_back(id);
  }
  valid(in.b.empty());
  s.segments.push_back(std::move(seg));
  s.bytes += b.size();
  s.pin = digest(b);
}
State restore(int dir, const Digest &pin) {
  require(pin != Digest{}, "empty index pin");
  std::vector<Bytes> chain;
  Digest prev = pin;
  U left = total_bytes;
  while (prev != Digest{}) {
    require(chain.size() < max_segments, "too many segments", Errc::capacity);
    chain.push_back(load(dir, prev, left));
    left -= chain.back().size();
    Cursor in{chain.back()};
    valid(in.number() == magic);
    prev = in.hash();
  }
  State s;
  for (auto i = chain.rbegin(); i != chain.rend(); ++i)
    append_segment(s, *i);
  valid(s.pin == pin);
  return s;
}
Sample project(const Record &r, U width, U left) {
  require(r.kind == RecordKind::wide, "expected a numeric wide row");
  auto w = decode_wide(r.payload);
  require(w.width == width, "logical width changed");
  require(w.fields.size() <= left, "too many indexed cells", Errc::capacity);
  Sample sample{r.exchange_ns, {}};
  sample.cells.reserve(w.fields.size());
  for (const auto &f : w.fields) {
    std::optional<I> value;
    if (!f.value.empty()) {
      I n;
      auto end = f.value.data() + f.value.size();
      auto [p, ec] = std::from_chars(f.value.data(), end, n);
      require(p == end && ec == std::errc{},
              "expected signed integer wide payload");
      value = n;
    }
    sample.cells.push_back({f.position, value});
  }
  return sample;
}
} // namespace

Digest extend(const Path &dir, std::optional<Digest> previous, Profile profile,
              const Path &source, U file, const Digest &root) {
  const Fd directory{filesystem_detail::open_directory(dir)};
  validate(profile);
  require(file && root != Digest{} && !source.empty() &&
              source.native().find('\0') == std::string::npos,
          "expected pinned D02 capture");
  State s;
  if (previous) {
    s = restore(directory.n, *previous);
    require(s.profile == profile, "profile changed", Errc::conflict);
  } else
    s.profile = profile;
  const bool ticks = profile.projection == Projection::ticks;
  OpenOptions options;
  options.expected_file_id = file;
  options.expected_root = root;
  auto head = plugins::open_closed_snapshot(
      ticks ? source : source / "manifest.hive", options);
  require(head.version() == 2 && !head.rows().empty(),
          "expected nonempty D02 input");
  require(!ticks || !(head.rows().front().ingress_ns == 0x3152445245564948 &&
                      head.rows().size() == 2 * head.generation()),
          "record manifest cannot supply ticks");
  if (!previous)
    s.stream = head.stream();
  require(head.stream() == s.stream, "wrong stream", Errc::conflict);
  if (previous && s.segments.back().file == file &&
      s.segments.back().root == root)
    return *previous;
  require(s.segments.size() < max_segments, "too many segments",
          Errc::capacity);
  U local = offset_for(s, file, head.epoch(), head.generation()),
    base = s.data.size();
  if (local) {
    const auto &last = s.segments.back();
    require(head.receipts()[last.generation - 1].root == last.root,
            "source history diverged", Errc::conflict);
  }
  if (ticks) {
    require(head.rows().size() > local &&
                head.rows().size() - local <= max_rows - base,
            "invalid tick extent", Errc::capacity);
    for (const auto &row : head.rows().subspan(local))
      s.data.push_back({row.exchange_ns, {{1, row.value}}});
    s.fields += s.data.size() - base;
  } else {
    RecordSnapshot records(source, options);
    require(records.size() > local && records.size() - local <= max_rows - base,
            "invalid wide extent", Errc::capacity);
    records.scan(
        [&](U, const Record &r) {
          s.data.push_back(project(r, profile.width, max_cells - s.fields));
          s.fields += s.data.back().cells.size();
        },
        local + 1);
  }
  Segment segment{file,
                  head.epoch(),
                  head.generation(),
                  local,
                  base,
                  s.data.size() - base,
                  root,
                  {}};
  auto begin = start(s, base);
  if (begin < s.data.size()) {
    segment.order.resize(s.data.size() - begin);
    std::iota(segment.order.begin(), segment.order.end(), begin);
    std::sort(segment.order.begin(), segment.order.end(),
              [&](U a, U b) { return s.less(a, b); });
  }
  auto bytes = encode(s, segment);
  require(bytes.size() <= total_bytes - s.bytes, "index size exceeded",
          Errc::capacity);
  return publish(directory.n, bytes);
}

Index::Index(const Path &dir, const Digest &pin) {
  const Fd directory{filesystem_detail::open_directory(dir)};
  state_ = std::make_shared<const State>(restore(directory.n, pin));
}
const Profile &Index::profile() const & noexcept { return state_->profile; }
U Index::rows() const noexcept { return state_->data.size(); }
} // namespace hivedb::vectors
