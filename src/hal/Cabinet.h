#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Reader for Microsoft cabinets (.cab), such as the CD's EMPIRES2.CAB, which
// holds most of the installed game. A cabinet's files lie end to end in
// folders, each folder one compressed stream; a folder is stored or LZX.
// Cabinets of a set (files split across several) are not read.
namespace HAL::Cabinet {

// A file: its path as stored, with / between folders, and where its bytes
// lie in its folder's stream.
struct File {
    std::string name;
    uint32_t size = 0;
    uint32_t offset = 0;
    uint16_t folder = 0;
};

// A folder: where its data blocks start, how many there are, and its
// compression (the low 4 bits: 0 stored, 3 LZX; bits 8-12 LZX's window).
struct Folder {
    uint32_t data_offset = 0;
    uint16_t blocks = 0;
    uint16_t compression = 0;
};

struct Archive {
    std::string path;
    std::vector<Folder> folders;
    std::vector<File> files;
    uint8_t block_reserve = 0;  // bytes reserved in each data block's header
};

// Reads the directory of the cabinet at `path`. False, with `error` set, if
// it is not one this reads.
bool Open(const std::string& path, Archive& archive, std::string& error);

// Called with each file and its bytes as soon as they are decoded, in order
// of the files' places in their folders. Returning false stops the reading.
using Sink = std::function<bool(const File& file, const std::vector<uint8_t>& bytes)>;

// Decodes every file of `archive`, folder by folder. Each data block's
// checksum, where one is stored, is checked. False, with `error` set, if the
// cabinet is damaged or `sink` stops it.
bool Extract(const Archive& archive, const Sink& sink, std::string& error);

} // namespace HAL::Cabinet
