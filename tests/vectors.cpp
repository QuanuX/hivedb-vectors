// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <hivedb/records.hpp>
#include <hivedb/vectors.hpp>
#include <hivedb/writer.hpp>
#include <iostream>
#include <random>
#include <unistd.h>

namespace {
using namespace hivedb;
using namespace hivedb::vectors;
using Path = std::filesystem::path;
using U = std::uint64_t;
using I = std::int64_t;
void check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
template <class F> void reject(F fn) {
  try {
    fn();
  } catch (const Error &) {
    return;
  }
  throw std::runtime_error("unexpected successful operation");
}
struct Workspace {
  Path dir;
  Workspace() {
    auto work = (std::filesystem::temp_directory_path() / "vector-check-XXXXXX")
                    .string();
    check(::mkdtemp(work.data()) != nullptr, "cannot create test directory");
    dir = work;
  }
  ~Workspace() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
};
void equivalent(const Index &index, const Request &q) {
  const auto a = index.exhaustive(q), b = index.nearest(q);
  check(a.hits == b.hits && a.pin == b.pin &&
            b.known_through == q.known_through &&
            b.exchange_ns == q.exchange_ns,
        "indexed and exhaustive results disagree");
}
void ticks(const Path &dir) {
  const auto a = dir / "a", b = dir / "b", fork = dir / "fork";
  create(a, 1, 2, 55);
  constexpr Profile p{Projection::ticks, 3, 2};
  auto write = [&](Path path, U file, Digest parent, U req,
                   std::initializer_list<Row> rows) {
    return append(path, file, parent, req, rows).root;
  };
  const auto h1 = write(a, 55, {}, 1, {{1, 1, 5, 300}, {2, 2, 7, 100}});
  const auto one = extend(dir, {}, p, a, 55, h1);
  namespace fs = std::filesystem;
  const auto child = dir / "real" / "child";
  fs::create_directories(child);
  fs::create_directory_symlink("real", dir / "alias");
  const auto redirected = dir / "alias" / "child";
  reject([&] { (void)extend(redirected, {}, p, a, 55, h1); });
  reject([&] { (void)extend(child / "..", {}, p, a, 55, h1); });
  check(fs::is_empty(child), "redirected publication wrote a file");
  check(extend(child, {}, p, a, 55, h1) == one, "nested index changed pin");
  reject([&] { (void)Index(redirected, one); });
  reject([&] { (void)Index(child / ".." / "child", one); });
  reject([&] { (void)Index(Path(dir.string() + std::string(1, '\0')), one); });
  const auto index_name = hex(one) + ".hvx";
  fs::remove(child / index_name);
  fs::create_symlink(dir / index_name, child / index_name);
  reject([&] { (void)Index(child, one); });
  reject([&] { (void)extend(child, {}, p, a, 55, h1); });
  check(fs::is_symlink(child / index_name), "publication replaced a symlink");
  Request q{Metric::euclidean, 9, 2, 16, {{1, 100}, {2, 200}, {3, 300}}};
  check(Index(dir, one).nearest(q).hits.empty(), "short history");
  const auto h2 = write(a, 55, h1, 2, {{3, 3, 8, 200}});
  auto two = extend(dir, one, p, a, 55, h2);
  check(extend(dir, two, p, a, 55, h2) == two &&
            extend(dir, one, p, a, 55, h2) == two,
        "retry identity");
  check(Index(dir, one).rows() == 2, "old version changed");
  reject([&] { (void)extend(dir, one, p, a, 55, h1); });
  reject([&] { (void)extend(dir, one, {Projection::ticks, 3, 3}, a, 55, h2); });
  create(fork, 1, 2, 55);
  auto alternate = write(fork, 55, {}, 1, {{1, 1, 5, 999}, {2, 2, 7, 100}});
  alternate = write(fork, 55, alternate, 2, {{3, 3, 8, 200}});
  reject([&] { (void)extend(dir, one, p, fork, 55, alternate); });

  create(b, 1, 3, 56);
  const auto h3 =
      write(b, 56, {}, 3, {{1, 4, 9, 300}, {2, 5, 100, 200}, {3, 6, 4, 300}});
  auto three = extend(dir, two, p, b, 56, h3);
  reject([&] { (void)extend(dir, three, p, a, 55, h2); });
  Index idx(dir, three);
  q.known_through = 6;
  auto hits = idx.nearest(q).hits;
  check(hits.size() == 2 && hits[0].distance == 0 &&
            hits[0].first.global == 2 && hits[0].first.file_id == 55 &&
            hits[0].first.source_root == h1 && hits[0].last.file_id == 56 &&
            hits[0].last.local == 1 && hits[0].last.global == 4 &&
            hits[0].last.source_root == h3,
        "rotation or visibility mismatch");
  check(std::abs(hits[1].distance - std::sqrt(6.0)) < 1e-12, "L2 scale");
  equivalent(idx, q);
  q.known_through = 3;
  check(idx.nearest(q).hits.size() == 1, "future row leaked");
  q.exchange_ns = 7;
  check(idx.nearest(q).hits.empty(), "hidden observation leaked");
  q.known_through = 7;
  reject([&] { (void)idx.nearest(q); });
  q.known_through = 1;
  q.point[0].value.reset();
  reject([&] { (void)idx.exhaustive(q); });
  const auto damaged = dir / (hex(one) + ".hvx");
  std::ofstream(damaged, std::ios::binary | std::ios::app).put('X');
  reject([&] { (void)Index(dir, three); });
  reject([&] { (void)extend(dir, two, p, b, 56, h3); });
}
void extremes(const Path &dir) {
  const auto file = dir / "extreme";
  create(file, 1, 1, 10);
  const std::array<Row, 2> rows{{{1, 1, 10, INT64_MIN}, {2, 2, 11, INT64_MIN}}};
  auto id = append(file, 10, {}, 1, rows).root;
  auto pin = extend(dir, {}, Profile{Projection::ticks, 2, 0}, file, 10, id);
  Index idx(dir, pin);
  Request q{Metric::euclidean, 11, 2, 1, {{1, INT64_MAX}, {2, INT64_MAX}}};
  using W = std::array<U, 3>;
  check(idx.nearest(q).hits.at(0).exact == W{1, UINT64_MAX - 3, 2},
        "L2 overflow");
  q.metric = Metric::manhattan;
  check(idx.nearest(q).hits.at(0).exact == W{0, 1, UINT64_MAX - 1},
        "L1 overflow");
  q.metric = Metric::normalized;
  reject([&] { (void)idx.nearest(q); });
  --*q.point[0].value;
  check(idx.nearest(q).hits.empty(), "constant candidate");
}
void sparse(const Path &dir) {
  constexpr U d = 1'000'000'000;
  constexpr Profile profile{Projection::wide, d, 0};
  auto file = dir / "wide";
  create_records(file, 2, 1, 21);
  Digest root{};
  U seq = 0;
  auto emit = [&](std::initializer_list<WideField> pairs,
                  std::optional<I> time = 10) {
    auto payload = encode_wide(d, pairs);
    const Record r{RecordKind::wide, 2, time, payload};
    root = append_records(file, 21, root, ++seq, {&r, 1}).root;
  };
  emit({{1, "3"}, {d, "4"}});
  emit({{1, "3"}, {8, ""}, {d, "4"}});
  emit({{1, "3"}, {8, "0"}, {d, "4"}});
  emit({{1, "6"}, {d, "8"}});
  emit({{1, "-3"}, {d, "-4"}});
  emit({{1, "0"}, {d, "0"}});
  emit({{1, "3"}, {d, "4"}}, {});
  emit({{1, "3"}, {d, "4"}}, 11);
  const auto p = extend(dir, {}, profile, file, 21, root);
  Index idx(dir, p);
  Request q{Metric::manhattan, 10, 8, 10, {{1, 3}, {d, 4}}};
  auto hits = idx.nearest(q).hits;
  check(hits.size() == 4 && hits.front().last.global == 1 &&
            hits[1].distance == 7 && hits[1].last.global == 4 &&
            hits[2].last.global == 6,
        "sparse shape or ties");
  q.point.insert(q.point.begin() + 1, Cell{8, {}});
  hits = idx.nearest(q).hits;
  check(hits.size() == 1 && hits[0].first.global == 2, "empty payload merged");
  q.point[1].value = 0;
  hits = idx.nearest(q).hits;
  check(hits.size() == 1 && hits[0].first.global == 3, "zero payload merged");
  q.point = {{1, 3}, {d, 4}};
  q.metric = Metric::cosine;
  hits = idx.nearest(q).hits;
  check(hits.size() == 3 && hits[0].distance == 0 && hits[1].distance == 0 &&
            hits[0].last.global == 1 && hits[1].last.global == 4 &&
            std::abs(hits[2].distance - 2) < 1e-12,
        "cosine direction or zero vector");
  equivalent(idx, q);
  q.metric = Metric::normalized;
  q.point = {{1, INT64_MAX - 1}, {d, INT64_MAX}};
  hits = idx.nearest(q).hits;
  check(hits.size() == 3 && hits[0].distance == 0 && hits[1].distance == 0 &&
            std::abs(hits[2].distance - std::sqrt(8.0)) < 1e-12,
        "normalized distance");
  q.point = {{1, 0}, {d, 0}};
  reject([&] { (void)idx.nearest(q); });
  q.metric = Metric::cosine;
  reject([&] { (void)idx.nearest(q); });
  q.point = {{d, 1}, {d, 2}};
  reject([&] { (void)idx.nearest(q); });
  emit({{1, "NaN"}});
  reject([&] { (void)extend(dir, p, profile, file, 21, root); });
  check(Index(dir, p).rows() == 8, "failed extension harmed prior index");
}
void plateaus(const Path &dir) {
  // Candidate 1 is hidden, candidate 2 is an exact visible hit. Candidate 3
  // crosses into a new epoch and must still win the tie over every later hit.
  auto a = dir / "flat-a", b = dir / "flat-b";
  create(a, 4, 1, 61);
  create(b, 4, 2, 62);
  const std::array<Row, 3> first{{{1, 1, 99, 7}, {2, 2, 2, 7}, {3, 3, 3, 7}}};
  std::vector<Row> second;
  for (U n = 1; n <= 512; ++n)
    second.push_back({n, static_cast<I>(n + 3), 4, 7});
  constexpr Profile p{Projection::ticks, 2, 0};
  const auto pin = extend(dir, {}, p, a, 61, append(a, 61, {}, 1, first).root);
  Index idx(dir, extend(dir, pin, p, b, 62, append(b, 62, {}, 1, second).root));
  for (auto metric : {Metric::manhattan, Metric::euclidean}) {
    Request q{metric, 4, idx.rows(), 2, {{1, 7}, {2, 7}}};
    const auto hits = idx.nearest(q);
    check(hits.hits.size() == 2 && hits.examined == 3 &&
              hits.hits[0].first.global == 2 &&
              hits.hits[1].first.file_id == 61 &&
              hits.hits[1].last.file_id == 62 &&
              hits.hits == idx.exhaustive(q).hits,
          "visible zeroes must retain earliest arrival across rotations");
    q.limit = 1;
    check(idx.nearest(q).examined == 2,
          "completed prefix should skip later segments");
    q.limit = 2;
    q.known_through = 3;
    equivalent(idx, q);
    check(idx.nearest(q).hits.size() == 1, "zero match past arrival cutoff");
    q.known_through = idx.rows();
    q.point = {{1, 8}, {2, 8}};
    const auto shifted = idx.nearest(q);
    check(shifted.hits == idx.exhaustive(q).hits &&
              shifted.hits[0].first.global == 2 && shifted.examined == 4,
          "shifted ties need only K visible copies per segment");
  }

  auto c = dir / "tie";
  create(c, 4, 3, 63);
  const std::array<Row, 4> values{
      {{1, 1, 1, 2}, {2, 2, 2, 2}, {3, 3, 3, 1}, {4, 4, 4, 1}}};
  Index tie(dir, extend(dir, {}, p, c, 63, append(c, 63, {}, 1, values).root));
  // The smaller coordinate is visited first. A zero angular distance there
  // must not hide an earlier proportional window in a different group.
  Request q{Metric::cosine, 4, 4, 1, {{1, 3}, {2, 3}}};
  equivalent(tie, q);
  check(tie.nearest(q).hits.at(0).first.global == 1, "proportional tie");
  // Equal first coordinates alone cannot prove an optimal full distance.
  // A nonzero tie on the opposite side of the pivot can win by arrival.
  for (auto metric : {Metric::euclidean, Metric::manhattan}) {
    q.metric = metric;
    q.point = {{1, 1}, {2, 2}};
    equivalent(tie, q);
    check(tie.nearest(q).hits.at(0).first.global == 1, "nonzero tie");
  }
}
void plateau_tails(const Path &dir) {
  constexpr Profile p{Projection::ticks, 3, 0};
  const auto a = dir / "constant-prefix", b = dir / "changed-tail";
  create(a, 6, 1, 81);
  create(b, 6, 2, 82);
  std::vector<Row> history;
  for (U n = 1; n <= 32; ++n)
    history.push_back({n, static_cast<I>(n), n == 2 ? 100 : 10, 50});
  const auto pin =
      extend(dir, {}, p, a, 81, append(a, 81, {}, 1, history).root);
  // Each start assigned to the second segment is 50, including the two
  // overlapping the rotation. Both unindexed tail prices are different.
  std::vector<Row> tail;
  for (U n = 1; n <= 16; ++n)
    tail.push_back({n, static_cast<I>(n + 32), n == 1 ? 99 : 10, 50});
  tail[14].value = 51;
  tail[15].value = 52;
  Index idx(dir, extend(dir, pin, p, b, 82, append(b, 82, {}, 1, tail).root));
  for (auto metric : {Metric::manhattan, Metric::euclidean}) {
    Request q{metric, 10, idx.rows(), 2, {{1, 51}, {2, 51}, {3, 52}}};
    auto r = idx.nearest(q);
    check(r.hits == idx.exhaustive(q).hits && r.hits[0].last.global == 48 &&
              r.hits[1].last.global == 47 && r.examined == 11,
          "changed suffix after a hidden plateau and a rotation");
    q.known_through = 47;
    r = idx.nearest(q);
    check(r.hits == idx.exhaustive(q).hits && r.hits[0].last.global == 47 &&
              r.hits[1].last.global == 5,
          "arrival cutoff inside changed tail");
    q.known_through = 46;
    r = idx.nearest(q);
    check(r.hits == idx.exhaustive(q).hits && r.hits[0].last.global == 5 &&
              r.hits[1].last.global == 6,
          "hidden ticks must not count toward K");
    q.exchange_ns = 9;
    check(idx.nearest(q).hits.empty(), "fully hidden plateau");
  }
  for (auto metric : {Metric::cosine, Metric::normalized}) {
    Request q{metric, 10, idx.rows(), 3, {{1, 50}, {2, 51}, {3, 52}}};
    equivalent(idx, q);
  }
}
void differential(const Path &dir) {
  auto file = dir / "many";
  create(file, 3, 1, 31);
  std::vector<Row> rows;
  for (I i = 0; i < 4096; ++i)
    rows.push_back({static_cast<U>(i + 1), i, (i * 7) % 101, i});
  const auto h = append(file, 31, {}, 1, rows).root;
  auto pin = extend(dir, {}, Profile{Projection::ticks, 3, 0}, file, 31, h);
  Index idx(dir, pin);
  Request q{Metric::manhattan, 101, 4096, 1, {{1, 907}, {2, 908}, {3, 909}}};
  auto fast = idx.nearest(q), slow = idx.exhaustive(q);
  check(fast.hits == slow.hits && fast.examined == 1 && slow.examined == 4094,
        "coordinate pruning");
  std::mt19937_64 gen(1715);
  for (int n = 0; n < 128; ++n) {
    q.metric = static_cast<Metric>(n % 4);
    q.limit = gen() % 14 + 1;
    q.exchange_ns = gen() % 102;
    q.known_through = gen() % 4097;
    auto x = static_cast<I>(gen() % 4096);
    q.point = {{1, x}, {2, x + 3}, {3, x - 1}};
    equivalent(idx, q);
  }
  std::cout << "128 differential queries passed. Indexed visits "
            << fast.examined << " vs exhaustive " << slow.examined
            << " for an exact unique match.\n";
}
} // namespace
int main() try {
  Workspace w;
  ticks(w.dir);
  extremes(w.dir);
  sparse(w.dir);
  plateaus(w.dir);
  plateau_tails(w.dir);
  differential(w.dir);
  std::cout << "Rotation, visibility, shape, sparse metrics, integrity and "
               "source checks passed.\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
