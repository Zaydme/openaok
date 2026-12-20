#pragma once
#include <cstdint>
#include <string>
#include <vector>

// The CD's audio tracks, from cdaudio.json: where each one's Red Book audio
// (44100 Hz, 16-bit, stereo) lies in the disc image in original_game_1999/.
// In a game the original plays the CD's tracks from 2 (the first audio
// track) to the last, in order, round from the first again.
//
// Presentation only: nothing here reaches the simulation.
namespace Audio::CdAudio {

struct Track {
    int number = 0;          // the track's number on the disc
    std::string path;        // the image file holding it
    uint64_t offset = 0;     // where its sound starts in that file, in bytes
    uint64_t bytes = 0;      // how long it is, in bytes
    bool big_endian = false; // samples stored most significant byte first
};

// Reads the table at `path`; image files are found in `folder`. Tracks whose
// file is not there are left out. False if the table cannot be read.
bool Load(const std::string& path, const std::string& folder);

// The audio tracks, in the disc's order; empty with no disc image.
const std::vector<Track>& Tracks();

// The playlist's position after `position` among `count` tracks: the next,
// round from the first again after the last. -1 starts at the first.
int Next(int position, int count);

} // namespace Audio::CdAudio
