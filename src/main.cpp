// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#include <charconv>
#include <hivedb/vectors.hpp>
#include <iomanip>
#include <iostream>

namespace {
using namespace hivedb;
using namespace hivedb::vectors;
using Text = std::string_view;
using U = std::uint64_t;

constexpr Text help =
    "hive-vectors extend DIR empty|PIN ticks|wide WIDTH DECIMALS CAPTURE "
    "FILE_ID ROOT\n"
    "hive-vectors verify DIR PIN\n"
    "hive-vectors nearest DIR PIN METRIC EXCHANGE_NS KNOWN_THROUGH K POS=VALUE "
    "...\n"
    "hive-vectors exhaustive DIR PIN METRIC EXCHANGE_NS KNOWN_THROUGH K "
    "POS=VALUE ...\n"
    "Metrics: manhattan, euclidean, cosine, normalized. Use POS= for empty.\n";
template <class T> T number(Text text) {
  T n{};
  const auto end = text.data() + text.size();
  auto [p, ec] = std::from_chars(text.data(), end, n);
  if (p != end || ec != std::errc{})
    throw Error(Errc::invalid_input, "invalid integer");
  return n;
}
Metric metric(Text text) {
  if (text == "manhattan")
    return Metric::manhattan;
  if (text == "euclidean")
    return Metric::euclidean;
  if (text == "cosine")
    return Metric::cosine;
  if (text == "normalized")
    return Metric::normalized;
  throw Error(Errc::invalid_input, "unknown metric");
}
void location(const Location &p) {
  std::cout << R"({"global":)" << p.global << R"(,"file_id":")" << p.file_id
            << R"(","epoch":")" << p.epoch << R"(","local":)" << p.local
            << R"(,"source_root":")" << hex(p.source_root) << R"("})";
}
void print(const Results &result) {
  std::cout << std::setprecision(17) << R"({"pin":")" << hex(result.pin)
            << R"(","stream":")" << result.stream << R"(","known_through":)"
            << result.known_through << R"(,"exchange_ns":")"
            << result.exchange_ns << R"(","examined":)" << result.examined
            << R"(,"hits":[)";
  bool comma = false;
  for (const auto &hit : result.hits) {
    if (comma)
      std::cout << ',';
    comma = true;
    std::cout << R"({"first":)";
    location(hit.first);
    std::cout << R"(,"last":)";
    location(hit.last);
    std::cout << R"(,"distance":)" << hit.distance;
    if (hit.exact) {
      auto x = *hit.exact;
      std::cout << R"(,"exact_be":[")" << x[0] << R"(",")" << x[1] << R"(",")"
                << x[2] << R"("])";
    }
    std::cout << '}';
  }
  std::cout << "]}\n";
}
} // namespace
int main(int argc, char **argv) try {
  if (argc == 2 && Text(argv[1]) == "--help") {
    std::cout << help;
    return 0;
  }
  if (argc == 10 && Text(argv[1]) == "extend") {
    std::optional<Digest> previous;
    if (Text(argv[3]) != "empty")
      previous = parse_digest(argv[3]);
    const Text source = argv[4];
    if (source != "ticks" && source != "wide")
      throw Error(Errc::invalid_input, "unknown projection");
    Profile profile{source == "ticks" ? Projection::ticks : Projection::wide,
                    number<U>(argv[5]), number<U>(argv[6])};
    const auto pin = extend(argv[2], previous, profile, argv[7],
                            number<U>(argv[8]), parse_digest(argv[9]));
    std::cout << hex(pin) << '\n';
  } else if (argc == 4 && Text(argv[1]) == "verify") {
    Index index(argv[2], parse_digest(argv[3]));
    auto p = index.profile();
    std::cout << "projection="
              << (p.projection == Projection::ticks ? "ticks" : "wide")
              << " width=" << p.width << " decimals=" << p.decimals
              << " rows=" << index.rows() << '\n';
  } else if (argc >= 9 &&
             (Text(argv[1]) == "nearest" || Text(argv[1]) == "exhaustive")) {
    Index index(argv[2], parse_digest(argv[3]));
    Request q{metric(argv[4]),
              number<std::int64_t>(argv[5]),
              number<U>(argv[6]),
              number<U>(argv[7]),
              {}};
    for (int i = 8; i < argc; ++i) {
      const Text cell = argv[i];
      const auto at = cell.find('=');
      if (at == cell.npos)
        throw Error(Errc::invalid_input, "expected POS=VALUE");
      Cell c{number<U>(cell.substr(0, at)), {}};
      if (at + 1 < cell.size())
        c.value = number<std::int64_t>(cell.substr(at + 1));
      q.point.push_back(c);
    }
    print(Text(argv[1]) == "nearest" ? index.nearest(q) : index.exhaustive(q));
  } else {
    std::cerr << help;
    return 2;
  }
  return std::cout.flush() ? 0 : 1;
} catch (const std::exception &e) {
  std::cerr << "hive-vectors: " << e.what() << '\n';
  return 1;
}
