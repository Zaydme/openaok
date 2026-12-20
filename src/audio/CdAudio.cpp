#include "audio/CdAudio.h"

#include <filesystem>
#include <fstream>
#include <iostream>

#include <nlohmann/json.hpp>

namespace Audio::CdAudio {

namespace {

std::vector<Track> g_tracks;

} // namespace

bool Load(const std::string& path, const std::string& folder) {
    g_tracks.clear();
    std::ifstream in(path);
    if (!in.is_open()) return false;
    nlohmann::json data = nlohmann::json::parse(in, nullptr, false);
    if (data.is_discarded() || !data.contains("tracks")) {
        std::cerr << "[CdAudio] Cannot read " << path << std::endl;
        return false;
    }
    for (const auto& entry : data["tracks"]) {
        Track track;
        track.number = entry.value("track", 0);
        track.path = (std::filesystem::path(folder) / entry.value("file", "")).string();
        track.offset = entry.value("offset", uint64_t{0});
        track.bytes = entry.value("bytes", uint64_t{0});
        track.big_endian = entry.value("swap", false);
        std::error_code error;
        const auto size = std::filesystem::file_size(track.path, error);
        if (error || track.bytes == 0 || track.offset + track.bytes > size) continue;
        g_tracks.push_back(std::move(track));
    }
    return true;
}

const std::vector<Track>& Tracks() { return g_tracks; }

int Next(int position, int count) {
    if (count <= 0) return -1;
    return position < 0 || position + 1 >= count ? 0 : position + 1;
}

} // namespace Audio::CdAudio
