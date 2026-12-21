// Unpacks a cabinet into a folder, keeping the folders its files are stored
// in. Used by prepare_data.py for GAME/EMPIRES2.CAB.
//
//   unpack_cab CABINET FOLDER

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <utility>

#include "hal/Cabinet.h"

namespace fs = std::filesystem;

namespace {

// `name` as a path under `root`, or empty if it would lead out of it (a
// part that is .. or names a drive).
fs::path Under(const fs::path& root, const std::string& name) {
    fs::path path = root;
    size_t start = 0;
    while (start <= name.size()) {
        const size_t end = std::min(name.find('/', start), name.size());
        const std::string part = name.substr(start, end - start);
        if (part == ".." || part.find(':') != std::string::npos) return {};
        if (!part.empty() && part != ".") path /= fs::u8path(part);
        start = end + 1;
    }
    return path == root ? fs::path() : path;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: unpack_cab CABINET FOLDER\n");
        return 2;
    }
    const fs::path root = fs::u8path(argv[2]);
    HAL::Cabinet::Archive archive;
    std::string error;
    if (!HAL::Cabinet::Open(argv[1], archive, error)) {
        std::fprintf(stderr, "unpack_cab: %s\n", error.c_str());
        return 1;
    }
    // Files being written, with their paths: usually one, more when files
    // share bytes.
    std::map<const HAL::Cabinet::File*, std::pair<fs::path, std::ofstream>> open;
    size_t written = 0;
    const bool ok = HAL::Cabinet::Extract(
        archive,
        [&](const HAL::Cabinet::File& file, uint64_t at, const uint8_t* data, size_t size) {
            auto& [path, out] = open[&file];
            if (at == 0) {
                path = Under(root, file.name);
                if (path.empty()) {
                    std::fprintf(stderr, "unpack_cab: %s leads out of the folder\n", file.name.c_str());
                    return false;
                }
                std::error_code code;
                fs::create_directories(path.parent_path(), code);
                out.open(path, std::ios::binary | std::ios::trunc);
            }
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
            if (at + size == file.size) out.close();
            if (!out) {
                std::fprintf(stderr, "unpack_cab: cannot write %s\n", path.string().c_str());
                return false;
            }
            if (at + size == file.size) {
                open.erase(&file);
                ++written;
            }
            return true;
        },
        error);
    if (!ok) {
        std::fprintf(stderr, "unpack_cab: %s\n", error.c_str());
        return 1;
    }
    std::printf("%zu files\n", written);
    return 0;
}
