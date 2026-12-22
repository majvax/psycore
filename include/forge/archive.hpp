// Package archives (docs/packages.md): a package's directory as one file, a
// zip, for plugins to be distributed and loaded without unpacking them.
//
//     forge::pack_package("plugins/com.studio.crm", "com.studio.crm.forgepkg");
//     runtime.load_plugin("com.studio.crm.forgepkg");
//
// SECURITY: an archive is parsed before its signature can be checked, so
// reading is strict: anything a package has no use for is refused. Nothing is
// ever written to disk.
// Built with FORGE_ARCHIVES (miniz); without it, reading and writing throw.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace forge {

// An archive could not be read or written.
class archive_error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Most files an archive may hold.
inline constexpr size_t max_archive_files = 4096;

// Whether this build reads and writes archives (FORGE_ARCHIVES).
[[nodiscard]] bool archives_supported();

// One file of a package, in memory.
struct package_file {
    std::string path; // relative, with '/'
    std::vector<uint8_t> bytes;

    bool operator==(const package_file&) const = default;
};

// Whether `path` can name a file of a package: relative, '/'-separated, no
// empty, "." or ".." part, no control character or backslash.
[[nodiscard]] bool valid_package_path(std::string_view path);

// The files of an archive, sorted by path. Throws archive_error for one that
// is damaged, holds more than max_archive_files files or more than
// `max_bytes` unpacked, the same path twice, a path valid_package_path
// refuses, or anything but plain files (directories, links, encryption).
[[nodiscard]] std::vector<package_file> read_archive(std::span<const uint8_t> archive, size_t max_bytes);

// An archive of `files`: the same bytes for the same files, whatever their
// order. Throws archive_error for files read_archive would refuse.
[[nodiscard]] std::vector<uint8_t> write_archive(std::span<const package_file> files);

// Writes package `dir` to `file`, as it is: signed, if it is. Throws
// archive_error, also for anything but regular files and directories.
void pack_package(const std::filesystem::path& dir, const std::filesystem::path& file);

} // namespace forge
