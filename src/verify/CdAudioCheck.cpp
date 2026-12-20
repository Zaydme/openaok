#include "verify/Harness.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "audio/CdAudio.h"

namespace Verify {

namespace {

namespace fs = std::filesystem;

// A file of `bytes` zero bytes at `path`.
void Write(const fs::path& path, size_t bytes) {
    std::ofstream out(path, std::ios::binary);
    const std::string zeros(bytes, '\0');
    out.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
}

} // namespace

// The CD's audio tracks are read from cdaudio.json as found in the disc
// image: a track whose image file is missing, or that runs past the file's
// end, is left out; the rest keep the disc's order, their place in the file
// and their byte order. In a game they play in order and round again from the
// first, as the original plays tracks 2 to the last off the disc.
bool CheckCdAudio() {
    std::error_code error;
    const fs::path root = fs::temp_directory_path(error) / "openaok-cdaudio-check";
    fs::remove_all(root, error);
    fs::create_directories(root, error);
    Write(root / "Track 2.bin", 2352 * 100);
    Write(root / "Track 5.bin", 2352 * 50);
    {
        std::ofstream json(root / "cdaudio.json");
        json << R"({"tracks": [
            {"track": 2, "file": "Track 2.bin", "offset": 352, "bytes": 2352, "swap": false},
            {"track": 3, "file": "Track 3.bin", "offset": 0, "bytes": 2352, "swap": false},
            {"track": 4, "file": "Track 2.bin", "offset": 2352, "bytes": 235200, "swap": false},
            {"track": 5, "file": "Track 5.bin", "offset": 4704, "bytes": 9408, "swap": true}
        ]})";
    }

    const char* verdict = nullptr;
    const bool read = Audio::CdAudio::Load((root / "cdaudio.json").string(), root.string());
    const auto& tracks = Audio::CdAudio::Tracks();
    int order[5] = {};
    int at = -1;
    for (int& position : order) position = at = Audio::CdAudio::Next(at, 2);
    if (!read) {
        verdict = "the table cannot be read";
    } else if (tracks.size() != 2 || tracks[0].number != 2 || tracks[1].number != 5) {
        verdict = "a missing image file or a track past its file's end is not left out";
    } else if (tracks[0].offset != 352 || tracks[0].bytes != 2352 ||
               fs::path(tracks[0].path) != root / "Track 2.bin" ||
               tracks[1].offset != 4704 || tracks[1].bytes != 9408) {
        verdict = "a track's file, offset or length is not as the table has it";
    } else if (tracks[0].big_endian || !tracks[1].big_endian) {
        verdict = "a track's byte order is not as the table has it";
    } else if (order[0] != 0 || order[1] != 1 || order[2] != 0 || order[3] != 1 ||
               order[4] != 0 || Audio::CdAudio::Next(-1, 0) != -1) {
        verdict = "the tracks do not play in order, round from the first again";
    } else if (!Audio::CdAudio::Load((root / "none.json").string(), root.string()) &&
               !Audio::CdAudio::Tracks().empty()) {
        verdict = "a missing table leaves tracks behind";
    }
    Audio::CdAudio::Load((root / "none.json").string(), root.string());
    fs::remove_all(root, error);
    std::printf("cdaudio=%s\n", verdict == nullptr ? "ok" : verdict);
    return verdict == nullptr;
}

} // namespace Verify
