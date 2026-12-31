// Copyright (c) 2026 QuanuX
// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <fcntl.h>
#include <filesystem>
#include <hivedb/reader.hpp>
#include <unistd.h>
#include <utility>

namespace hivedb::filesystem_detail {
// The caller selects an existing directory. Resolve each child relative to
// its pinned parent so a symlink in any position fails before the first write.
inline int open_directory(const std::filesystem::path &path) {
  if (path.empty() || path.native().find('\0') != std::string::npos)
    throw Error(Errc::invalid_input, "invalid directory path");
  constexpr int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
  const auto relative = path.relative_path();
  const char *anchor = path.is_absolute() ? "/" : ".";
#ifdef __APPLE__
  // Resolve the macOS system aliases without following a filesystem link.
  if (path.is_absolute() && !relative.empty() &&
      (*relative.begin() == "tmp" || *relative.begin() == "var"))
    anchor = "/private";
#endif
  struct Handle {
    int fd;
    ~Handle() {
      if (fd >= 0)
        ::close(fd);
    }
  } current{::open(anchor, flags)};
  if (current.fd < 0)
    throw Error(Errc::io, "cannot open directory anchor");
  for (const auto &part : relative) {
    if (part.empty() || part == ".")
      continue;
    if (part == ".." || part.has_parent_path() || part.has_root_path())
      throw Error(Errc::invalid_input, "invalid directory component");
    const int child = ::openat(current.fd, part.c_str(), flags);
    if (child < 0)
      throw Error(Errc::io, "expected an existing directory without symbolic links");
    ::close(std::exchange(current.fd, child));
  }
  return std::exchange(current.fd, -1);
}
} // namespace hivedb::filesystem_detail
