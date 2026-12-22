// Package archives (forge/archive.hpp): zip files, by miniz.
#include <forge/archive.hpp>
#include <forge/version.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

#if FORGE_ARCHIVES
// miniz, compiled in this file: its functions are static (MINIZ_EXPORT, see
// cmake/build/miniz.cmake), so they can't clash with a miniz your application
// links. Memory only: no stdio, no clock.
// clang-format off
#include <miniz.h>
#include <miniz.c>
#include <miniz_tdef.c>
#include <miniz_tinfl.c>
#include <miniz_zip.c>
// clang-format on
#endif

namespace forge {

bool valid_package_path(std::string_view path)
{
    if (path.empty() || path.size() > 1024 || path.front() == '/'
        || std::ranges::any_of(path, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == '\\'; })) {
        return false;
    }
    while (!path.empty()) {
        const size_t end = path.find('/');
        const std::string_view part = path.substr(0, end);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        path.remove_prefix(end == std::string_view::npos ? path.size() : end + 1);
        if (end != std::string_view::npos && path.empty()) {
            return false; // a trailing '/'
        }
    }
    return true;
}

#if FORGE_ARCHIVES

namespace {

[[noreturn]] void fail(const std::string& why)
{
    throw archive_error(why);
}

struct zip_reader {
    mz_zip_archive zip{};

    explicit zip_reader(std::span<const uint8_t> bytes)
    {
        if (mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY) == 0) {
            fail(std::format("not a package archive: {}", problem()));
        }
    }
    ~zip_reader() { mz_zip_reader_end(&zip); }
    zip_reader(const zip_reader&) = delete;
    zip_reader& operator=(const zip_reader&) = delete;
    zip_reader(zip_reader&&) = delete;
    zip_reader& operator=(zip_reader&&) = delete;

    [[nodiscard]] std::string_view problem() { return mz_zip_get_error_string(mz_zip_get_last_error(&zip)); }

    // The name of file `i`, whole: a stat's is cut at 511 bytes, or at a NUL.
    [[nodiscard]] std::string name(mz_uint i)
    {
        const mz_uint size = mz_zip_reader_get_filename(&zip, i, nullptr, 0); // with its terminator
        if (size <= 1) {
            fail("the archive has a file without a name");
        }
        std::string out(size, '\0');
        mz_zip_reader_get_filename(&zip, i, out.data(), size);
        out.pop_back();
        return out;
    }
};

struct zip_writer {
    mz_zip_archive zip{};

    zip_writer()
    {
        if (mz_zip_writer_init_heap(&zip, 0, 0) == 0) {
            fail("cannot make an archive");
        }
    }
    ~zip_writer() { mz_zip_writer_end(&zip); }
    zip_writer(const zip_writer&) = delete;
    zip_writer& operator=(const zip_writer&) = delete;
    zip_writer(zip_writer&&) = delete;
    zip_writer& operator=(zip_writer&&) = delete;
};

// Sorts `files`, whose paths must be valid and different.
void normalize(std::vector<package_file>& files)
{
    for (const package_file& f : files) {
        if (!valid_package_path(f.path)) {
            fail(std::format("not a path in a package: '{}'", f.path));
        }
    }
    std::ranges::sort(files, {}, &package_file::path);
    if (const auto twice = std::ranges::adjacent_find(files, {}, &package_file::path); twice != files.end()) {
        fail(std::format("{} is in the archive twice", twice->path));
    }
}

} // namespace

bool archives_supported()
{
    return true;
}

std::vector<package_file> read_archive(std::span<const uint8_t> archive, size_t max_bytes)
{
    zip_reader reader(archive);
    const mz_uint count = mz_zip_reader_get_num_files(&reader.zip);
    if (count > max_archive_files) {
        fail(std::format("the archive has {} files, more than the limit ({})", count, max_archive_files));
    }
    std::vector<package_file> files;
    files.reserve(count);
    size_t left = max_bytes;
    for (mz_uint i = 0; i < count; ++i) {
        package_file f{reader.name(i), {}};
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&reader.zip, i, &stat) == 0) {
            fail(std::format("the archive is damaged: {}", reader.problem()));
        }
        // The high half of its attributes: a Unix mode, whose type is a regular file's, or not given.
        const uint32_t type = (stat.m_external_attr >> 16U) & 0xF000U;
        if (stat.m_is_directory != 0 || (type != 0 && type != 0x8000U)) {
            fail(std::format("'{}' is not a regular file: an archive holds only those", f.path));
        }
        if (stat.m_is_encrypted != 0 || stat.m_is_supported == 0) {
            fail(std::format("{} is encrypted, or compressed in a way other than deflate", f.path));
        }
        // Before anything is allocated for it.
        if (stat.m_uncomp_size > left) {
            fail(std::format("the archive holds more than {} bytes", max_bytes));
        }
        left -= static_cast<size_t>(stat.m_uncomp_size);
        f.bytes.resize(static_cast<size_t>(stat.m_uncomp_size));
        if (!f.bytes.empty() && mz_zip_reader_extract_to_mem(&reader.zip, i, f.bytes.data(), f.bytes.size(), 0) == 0) {
            fail(std::format("{} is damaged: {}", f.path, reader.problem()));
        }
        files.push_back(std::move(f));
    }
    normalize(files);
    return files;
}

std::vector<uint8_t> write_archive(std::span<const package_file> files)
{
    if (files.size() > max_archive_files) {
        fail(std::format("{} files, more than an archive may hold ({})", files.size(), max_archive_files));
    }
    std::vector<package_file> sorted(files.begin(), files.end());
    normalize(sorted);
    zip_writer writer;
    for (const package_file& f : sorted) {
        if (mz_zip_writer_add_mem(&writer.zip, f.path.c_str(), f.bytes.data(), f.bytes.size(), MZ_BEST_COMPRESSION)
            == 0) {
            fail(std::format("cannot add {} to the archive: {}", f.path,
                             mz_zip_get_error_string(mz_zip_get_last_error(&writer.zip))));
        }
    }
    void* data = nullptr;
    size_t size = 0;
    if (mz_zip_writer_finalize_heap_archive(&writer.zip, &data, &size) == 0) {
        fail("cannot finish the archive");
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    std::vector<uint8_t> out(bytes, bytes + size);
    mz_free(data);
    return out;
}

void pack_package(const std::filesystem::path& dir, const std::filesystem::path& file)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(dir, ec))) {
        fail(std::format("{} is not a directory", dir.string()));
    }
    std::vector<package_file> files;
    std::filesystem::recursive_directory_iterator it(dir, std::filesystem::directory_options::none, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code status_error;
        const auto status = it->symlink_status(status_error);
        if (std::filesystem::is_directory(status)) {
            continue;
        }
        const std::string path = it->path().lexically_relative(dir).generic_string();
        if (!std::filesystem::is_regular_file(status)) {
            fail(std::format("{} is not a regular file", path));
        }
        std::ifstream in(it->path(), std::ios::binary);
        package_file f{path, {std::istreambuf_iterator<char>(in), {}}};
        if (!in.is_open() || in.bad()) {
            fail(std::format("cannot read {}", it->path().string()));
        }
        files.push_back(std::move(f));
    }
    if (ec) {
        fail(std::format("cannot list {}: {}", dir.string(), ec.message()));
    }
    const std::vector<uint8_t> bytes = write_archive(files);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out.flush()) {
        fail(std::format("cannot write {}", file.string()));
    }
}

#else // FORGE_ARCHIVES

namespace {
[[noreturn]] void unsupported()
{
    throw archive_error("this build has no package archives (FORGE_ARCHIVES=OFF)");
}
} // namespace

bool archives_supported()
{
    return false;
}
std::vector<package_file> read_archive(std::span<const uint8_t>, size_t)
{
    unsupported();
}
std::vector<uint8_t> write_archive(std::span<const package_file>)
{
    unsupported();
}
void pack_package(const std::filesystem::path&, const std::filesystem::path&)
{
    unsupported();
}

#endif // FORGE_ARCHIVES

} // namespace forge
