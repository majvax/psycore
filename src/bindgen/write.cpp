#include "bindgen/write.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>

namespace forge::detail {

void write_if_changed(const std::string& code, const std::filesystem::path& path)
{
    if (std::ifstream existing(path, std::ios::binary); existing) {
        std::ostringstream current;
        current << existing.rdbuf();
        if (current.str() == code) {
            return; // unchanged: keep its timestamp
        }
    }
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    std::ofstream file(path, std::ios::binary);
    if (!(file << code)) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

} // namespace forge::detail
