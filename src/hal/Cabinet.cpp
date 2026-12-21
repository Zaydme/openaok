#include "hal/Cabinet.h"

#include <algorithm>
#include <fstream>

#include "hal/Lzx.h"

namespace HAL::Cabinet {

namespace {

constexpr uint32_t kSignature = 0x4643534D;  // "MSCF"
constexpr size_t kHeaderSize = 36;
constexpr size_t kFolderSize = 8;
constexpr size_t kFileSize = 16;
constexpr size_t kBlockHeaderSize = 8;
constexpr size_t kMaxName = 1024;
constexpr uint64_t kMaxBlockUnpacked = 65535;  // a data block's unpacked size is 16 bits

constexpr uint16_t kFlagPrevious = 0x0001;
constexpr uint16_t kFlagNext = 0x0002;
constexpr uint16_t kFlagReserve = 0x0004;
constexpr uint16_t kFirstSharedFolder = 0xFFFD;  // folder numbers for files split across cabinets
constexpr uint16_t kAttributeUtf8 = 0x0080;

constexpr uint16_t kCompressionMask = 0x000F;
constexpr uint16_t kStored = 0;
constexpr uint16_t kLzx = 3;

uint16_t U16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t U32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

bool ReadAt(std::ifstream& in, uint64_t offset, uint8_t* out, size_t size) {
    in.clear();
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(size));
    return static_cast<size_t>(in.gcount()) == size;
}

// A data block's checksum: its bytes XORed as 32-bit little-endian words,
// the last 1-3 bytes taken high to low, then the same over its two sizes.
uint32_t Checksum(const uint8_t* data, size_t size, uint32_t sum) {
    size_t i = 0;
    for (; i + 4 <= size; i += 4) sum ^= U32(data + i);
    uint32_t tail = 0;
    switch (size & 3) {
    case 3: tail |= static_cast<uint32_t>(data[i++]) << 16; [[fallthrough]];
    case 2: tail |= static_cast<uint32_t>(data[i++]) << 8; [[fallthrough]];
    case 1: tail |= data[i]; break;
    default: break;
    }
    return sum ^ tail;
}

// A stored name as UTF-8, with / between folders. Names not flagged UTF-8
// are taken as Latin-1.
std::string Name(const uint8_t* begin, const uint8_t* end, bool utf8) {
    std::string name;
    for (const uint8_t* p = begin; p != end; ++p) {
        const uint8_t c = *p;
        if (c == '\\') {
            name += '/';
        } else if (c < 0x80 || utf8) {
            name += static_cast<char>(c);
        } else {
            name += static_cast<char>(0xC0 | c >> 6);
            name += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return name;
}

// Hands each file the part of `chunk` (at `start` in its folder's stream)
// that is its. `files` are one folder's, ordered by offset; `next` is the
// first not yet begun and `open` those begun and not yet whole, with how
// much of each has been handed over.
struct Delivery {
    std::vector<const File*> files;
    size_t next = 0;
    std::vector<std::pair<const File*, uint64_t>> open;
};

bool Deliver(Delivery& delivery, const uint8_t* chunk, uint64_t start, uint32_t size, const Sink& sink,
             std::string& error) {
    const uint64_t end = start + size;
    while (delivery.next < delivery.files.size() && delivery.files[delivery.next]->offset < end) {
        delivery.open.emplace_back(delivery.files[delivery.next++], 0);
    }
    for (size_t i = 0; i < delivery.open.size();) {
        auto& [file, done] = delivery.open[i];
        const uint64_t from = std::max<uint64_t>(start, file->offset + done);
        const uint64_t to = std::min<uint64_t>(end, uint64_t{file->offset} + file->size);
        if (from < to) {
            if (!sink(*file, done, chunk + (from - start), static_cast<size_t>(to - from))) {
                error = "reading stopped at " + file->name;
                return false;
            }
            done += to - from;
        }
        if (done == file->size) {
            delivery.open.erase(delivery.open.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    return true;
}

// Reads a folder's data blocks one after another, checking each one's
// checksum where one is stored.
struct Blocks {
    std::ifstream& in;
    const Archive& archive;
    const Folder& folder;
    uint64_t at = 0;
    uint16_t next = 0;
    std::string error;
};

// Appends the next block's bytes to `out`, setting `unpacked` to what they
// unpack to. False at the folder's end (`error` empty) or on damage, with
// `out` as it was.
bool NextBlock(Blocks& blocks, std::vector<uint8_t>& out, uint16_t& unpacked) {
    if (blocks.next == blocks.folder.blocks || !blocks.error.empty()) return false;
    uint8_t header[kBlockHeaderSize];
    if (!ReadAt(blocks.in, blocks.at, header, kBlockHeaderSize)) {
        blocks.error = "the cabinet ends inside a folder's data";
        return false;
    }
    const uint32_t stored_sum = U32(header);
    const uint16_t packed = U16(header + 4);
    unpacked = U16(header + 6);
    blocks.at += kBlockHeaderSize + blocks.archive.block_reserve;
    const size_t first = out.size();
    out.resize(first + packed);
    if (!ReadAt(blocks.in, blocks.at, out.data() + first, packed)) {
        out.resize(first);
        blocks.error = "the cabinet ends inside a folder's data";
        return false;
    }
    blocks.at += packed;
    if (stored_sum != 0 && Checksum(header + 4, 4, Checksum(out.data() + first, packed, 0)) != stored_sum) {
        out.resize(first);
        blocks.error = "a data block's checksum is wrong: the cabinet is damaged";
        return false;
    }
    if (unpacked == 0) {
        out.resize(first);
        blocks.error = "a folder runs on into another cabinet";
        return false;
    }
    ++blocks.next;
    return true;
}

bool ExtractFolder(std::ifstream& in, const Archive& archive, uint16_t index, const Sink& sink, std::string& error) {
    const Folder& folder = archive.folders[index];
    Delivery delivery;
    for (const File& file : archive.files) {
        if (file.folder == index) delivery.files.push_back(&file);
    }
    std::stable_sort(delivery.files.begin(), delivery.files.end(),
                     [](const File* a, const File* b) { return a->offset < b->offset; });
    // Empty files are whole before any data.
    for (const File* file : delivery.files) {
        if (file->size == 0 && !sink(*file, 0, nullptr, 0)) {
            error = "reading stopped at " + file->name;
            return false;
        }
    }
    delivery.files.erase(std::remove_if(delivery.files.begin(), delivery.files.end(),
                                        [](const File* f) { return f->size == 0; }),
                         delivery.files.end());
    // A block unpacks to at most kMaxBlockUnpacked bytes, so no file can lie
    // past that many per block; checked before anything is decoded.
    const uint64_t stream_limit = uint64_t{folder.blocks} * kMaxBlockUnpacked;
    for (const File* file : delivery.files) {
        if (uint64_t{file->offset} + file->size > stream_limit) {
            error = "a file is larger than its folder's blocks can hold";
            return false;
        }
    }

    const uint16_t method = folder.compression & kCompressionMask;
    if (method != kStored && method != kLzx) {
        error = "a folder is compressed with a method other than LZX (type " + std::to_string(method) + ")";
        return false;
    }

    Blocks blocks{in, archive, folder, folder.data_offset, 0, {}};
    uint64_t stream = 0;
    if (method == kStored) {
        // A stored folder's blocks are its stream.
        std::vector<uint8_t> block;
        uint16_t unpacked = 0;
        while (block.clear(), NextBlock(blocks, block, unpacked)) {
            if (block.size() != unpacked) {
                error = "a stored block's sizes differ";
                return false;
            }
            if (!Deliver(delivery, block.data(), stream, unpacked, sink, error)) return false;
            stream += unpacked;
        }
    } else {
        // An LZX folder's blocks are one compressed stream, each block a frame
        // of its output. The decoder reads blocks as it needs them, which may
        // be ahead of the frame it is decoding, so each block's frame size
        // waits in `sizes` until its frame is decoded.
        std::vector<uint16_t> sizes;
        size_t decoded = 0;
        Lzx::Decoder decoder;
        const int window_bits = (folder.compression >> 8) & 0x1F;
        const bool begun = Lzx::Begin(decoder, window_bits, [&](std::vector<uint8_t>& input) {
            uint16_t unpacked = 0;
            if (!NextBlock(blocks, input, unpacked)) return false;
            sizes.push_back(unpacked);
            return true;
        });
        if (!begun) {
            error = decoder.error;
            return false;
        }
        std::vector<uint8_t> frame(Lzx::kFrameSize);
        for (uint16_t b = 0; b < folder.blocks; ++b) {
            // The frame's block has not been read yet: read it ahead.
            if (decoded == sizes.size() && !Lzx::ReadAhead(decoder)) break;
            const uint16_t size = sizes[decoded++];
            if (!Lzx::DecodeFrame(decoder, frame.data(), size)) {
                // A damaged block the decoder read ahead into says more than
                // what it made of the bytes it did not get.
                error = blocks.error.empty() ? std::string("LZX: ") + decoder.error : blocks.error;
                return false;
            }
            if (!Deliver(delivery, frame.data(), stream, size, sink, error)) return false;
            stream += size;
        }
    }
    if (!blocks.error.empty()) {
        error = blocks.error;
        return false;
    }

    if (delivery.next != delivery.files.size() || !delivery.open.empty()) {
        error = "a file runs past the end of its folder";
        return false;
    }
    return true;
}

} // namespace

bool Open(const std::string& path, Archive& archive, std::string& error) {
    archive = Archive{};
    archive.path = path;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        error = "cannot open " + path;
        return false;
    }
    in.seekg(0, std::ios::end);
    const uint64_t file_size = static_cast<uint64_t>(in.tellg());

    uint8_t header[kHeaderSize];
    if (!ReadAt(in, 0, header, kHeaderSize) || U32(header) != kSignature) {
        error = path + " is not a cabinet";
        return false;
    }
    const uint32_t files_offset = U32(header + 16);
    const uint16_t folder_count = U16(header + 26);
    const uint16_t file_count = U16(header + 28);
    const uint16_t flags = U16(header + 30);
    if ((flags & (kFlagPrevious | kFlagNext)) != 0) {
        error = path + " is one of a set of cabinets, which this does not read";
        return false;
    }

    uint64_t at = kHeaderSize;
    uint8_t folder_reserve = 0;
    if ((flags & kFlagReserve) != 0) {
        uint8_t reserve[4];
        if (!ReadAt(in, at, reserve, 4)) {
            error = path + " ends in its header";
            return false;
        }
        folder_reserve = reserve[2];
        archive.block_reserve = reserve[3];
        at += 4 + U16(reserve);
    }

    for (uint16_t i = 0; i < folder_count; ++i) {
        uint8_t entry[kFolderSize];
        if (!ReadAt(in, at, entry, kFolderSize)) {
            error = path + " ends in its folders";
            return false;
        }
        archive.folders.push_back({U32(entry), U16(entry + 4), U16(entry + 6)});
        at += kFolderSize + folder_reserve;
    }

    // The files: a fixed part each, then the name up to a zero byte.
    if (files_offset >= file_size) {
        error = path + " has no room for its files";
        return false;
    }
    std::vector<uint8_t> table(static_cast<size_t>(
        std::min<uint64_t>(file_size - files_offset, uint64_t{file_count} * (kFileSize + kMaxName + 1))));
    if (!ReadAt(in, files_offset, table.data(), table.size())) {
        error = path + " ends in its files";
        return false;
    }
    size_t pos = 0;
    for (uint16_t i = 0; i < file_count; ++i) {
        if (pos + kFileSize > table.size()) {
            error = path + " ends in its files";
            return false;
        }
        const uint8_t* entry = table.data() + pos;
        File file;
        file.size = U32(entry);
        file.offset = U32(entry + 4);
        file.folder = U16(entry + 8);
        const uint16_t attributes = U16(entry + 14);
        const uint8_t* name = entry + kFileSize;
        const uint8_t* limit = table.data() + std::min(table.size(), pos + kFileSize + kMaxName + 1);
        const uint8_t* name_end = std::find(name, limit, uint8_t{0});
        if (name_end == limit) {
            error = path + " has a file name that does not end";
            return false;
        }
        file.name = Name(name, name_end, (attributes & kAttributeUtf8) != 0);
        if (file.folder >= kFirstSharedFolder) {
            error = file.name + " is split across cabinets, which this does not read";
            return false;
        }
        if (file.folder >= folder_count) {
            error = file.name + " names a folder the cabinet does not have";
            return false;
        }
        archive.files.push_back(std::move(file));
        pos = static_cast<size_t>(name_end - table.data()) + 1;
    }
    return true;
}

bool Extract(const Archive& archive, const Sink& sink, std::string& error) {
    std::ifstream in(archive.path, std::ios::binary);
    if (!in.is_open()) {
        error = "cannot open " + archive.path;
        return false;
    }
    for (uint16_t i = 0; i < archive.folders.size(); ++i) {
        if (!ExtractFolder(in, archive, i, sink, error)) return false;
    }
    return true;
}

} // namespace HAL::Cabinet
