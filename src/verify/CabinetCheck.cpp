#include "verify/Harness.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "hal/Cabinet.h"
#include "hal/Lzx.h"

namespace Verify {

namespace {

namespace fs = std::filesystem;

// --- A small LZX writer --------------------------------------------------
// Enough of LZX to write each kind of block: an uncompressed block, then a
// verbatim and an aligned one with literals, matches at new and repeated
// offsets, long matches through the length tree, and tree lengths sent with
// every pretree code. A window of 2^15 bytes, one frame, so the second and
// third frames reach back round the window's end.

constexpr int kWindowBits = 15;
constexpr uint32_t kFrame = 32768;
constexpr int kSlots = 30;            // position slots of a 2^15 window
constexpr int kUsedSlots = 16;        // the matches here use slots 0-15
constexpr uint32_t kMaxOffset = 253;  // slot 15's last offset
constexpr uint32_t kMaxMatch = 257;
constexpr int32_t kIntelSize = 12000000;

struct Bits {
    std::vector<uint8_t> out;
    uint32_t word = 0;
    int count = 0;
    void Put(uint32_t value, int bits) {
        for (int i = bits - 1; i >= 0; --i) {
            word = word << 1 | ((value >> i) & 1);
            if (++count == 16) {
                out.push_back(static_cast<uint8_t>(word));
                out.push_back(static_cast<uint8_t>(word >> 8));
                word = 0;
                count = 0;
            }
        }
    }
    void Align() {
        while (count != 0) Put(0, 1);
    }
};

struct Code {
    uint32_t bits = 0;
    int length = 0;
};

// Canonical codes for `lengths`: shorter first, then by symbol.
std::vector<Code> Codes(const std::vector<int>& lengths) {
    std::vector<Code> codes(lengths.size());
    uint32_t code = 0;
    for (int len = 1; len <= 16; ++len) {
        for (size_t s = 0; s < lengths.size(); ++s) {
            if (lengths[s] == len) codes[s] = {code++, len};
        }
        code <<= 1;
    }
    return codes;
}

void Put(Bits& bits, const Code& code) {
    bits.Put(code.bits, code.length);
}

int SlotExtra(int slot) {
    return slot < 4 ? 0 : (slot - 2) / 2;
}

uint32_t SlotBase(int slot) {
    uint32_t base = 0;
    for (int s = 0; s < slot; ++s) base += 1u << SlotExtra(s);
    return base;
}

// Sends lengths[first, last) as changes to previous[first, last), using the
// pretree's runs where they fit: 18 and 17 for zeros, 19 for repeats.
void PutLengths(Bits& bits, const std::vector<int>& lengths, std::vector<int>& previous, size_t first,
                size_t last) {
    std::vector<int> pre(20, 5);
    for (int i = 0; i < 12; ++i) pre[static_cast<size_t>(i)] = 4;
    for (int len : pre) bits.Put(static_cast<uint32_t>(len), 4);
    const std::vector<Code> codes = Codes(pre);
    auto delta = [&](size_t at, int value) { return ((previous[at] - value) % 17 + 17) % 17; };
    for (size_t x = first; x < last;) {
        size_t same = 1;
        while (x + same < last && lengths[x + same] == lengths[x]) ++same;
        if (lengths[x] == 0 && same >= 20) {
            const size_t run = std::min<size_t>(same, 51);
            Put(bits, codes[18]);
            bits.Put(static_cast<uint32_t>(run - 20), 5);
            for (size_t i = 0; i < run; ++i) previous[x++] = 0;
        } else if (lengths[x] == 0 && same >= 4) {
            const size_t run = std::min<size_t>(same, 19);
            Put(bits, codes[17]);
            bits.Put(static_cast<uint32_t>(run - 4), 4);
            for (size_t i = 0; i < run; ++i) previous[x++] = 0;
        } else if (same >= 4) {
            const size_t run = std::min<size_t>(same, 5);
            Put(bits, codes[19]);
            bits.Put(static_cast<uint32_t>(run - 4), 1);
            Put(bits, codes[static_cast<size_t>(delta(x, lengths[x]))]);
            for (size_t i = 0; i < run; ++i, ++x) previous[x] = lengths[x];
        } else {
            Put(bits, codes[static_cast<size_t>(delta(x, lengths[x]))]);
            previous[x] = lengths[x];
            ++x;
        }
    }
}

struct Writer {
    Bits bits;
    std::vector<int> main_lengths;
    std::vector<int> length_lengths;
    std::vector<int> main_previous;
    std::vector<int> length_previous;
    uint32_t r[3] = {1, 1, 1};
    std::vector<size_t> frame_ends;  // compressed size at each frame's end
};

// Writes `data[from, to)` as one block of `type` (1 verbatim, 2 aligned, 3
// uncompressed), aligning the input at each frame's end.
void PutBlock(Writer& w, const std::vector<uint8_t>& data, uint32_t from, uint32_t to, int type) {
    const uint32_t length = to - from;
    w.bits.Put(static_cast<uint32_t>(type), 3);
    w.bits.Put(length >> 8, 16);
    w.bits.Put(length & 0xFF, 8);
    auto frame_end = [&](uint32_t at) {
        if (at % kFrame == 0) {
            w.bits.Align();
            w.frame_ends.push_back(w.bits.out.size());
        }
    };
    if (type == 3) {
        if (w.bits.count == 0) w.bits.Put(0, 16);
        w.bits.Align();
        for (uint32_t value : w.r) {
            for (int i = 0; i < 4; ++i) w.bits.out.push_back(static_cast<uint8_t>(value >> (8 * i)));
        }
        for (uint32_t at = from; at < to;) {
            w.bits.out.push_back(data[at++]);
            frame_end(at);
        }
        if ((length & 1) != 0) w.bits.out.push_back(0);
        return;
    }

    // Uneven lengths, so an aligned code is not just the offset's low bits.
    const std::vector<int> aligned = {1, 2, 3, 4, 5, 6, 7, 7};
    if (type == 2) {
        for (int len : aligned) w.bits.Put(static_cast<uint32_t>(len), 3);
    }
    PutLengths(w.bits, w.main_lengths, w.main_previous, 0, 256);
    PutLengths(w.bits, w.main_lengths, w.main_previous, 256, w.main_lengths.size());
    PutLengths(w.bits, w.length_lengths, w.length_previous, 0, w.length_lengths.size());
    const std::vector<Code> main = Codes(w.main_lengths);
    const std::vector<Code> lengths = Codes(w.length_lengths);
    const std::vector<Code> aligned_codes = Codes(aligned);

    for (uint32_t at = from; at < to;) {
        const uint32_t limit = std::min({kMaxMatch, to - at, kFrame - at % kFrame});
        auto match = [&](uint32_t offset) {
            uint32_t len = 0;
            if (offset == 0 || offset > at) return len;
            while (len < limit && data[at + len] == data[at + len - offset]) ++len;
            return len;
        };
        // A repeated offset if it matches as well as any; else the longest.
        int repeat = -1;
        uint32_t best = 0;
        for (int i = 0; i < 3; ++i) {
            const uint32_t len = match(w.r[i]);
            if (len >= 2 && len > best) {
                best = len;
                repeat = i;
            }
        }
        uint32_t offset = 0;
        for (uint32_t o = 1; o <= kMaxOffset; ++o) {
            const uint32_t len = match(o);
            if (len > best + 1) {
                best = len;
                offset = o;
                repeat = -1;
            }
        }
        if (best < 3 && repeat < 0) {
            Put(w.bits, main[data[at]]);
            frame_end(++at);
            continue;
        }
        int slot = repeat;
        if (repeat < 0) {
            slot = 3;
            while (slot + 1 < kUsedSlots && SlotBase(slot + 1) <= offset + 2) ++slot;
        }
        const uint32_t header = std::min<uint32_t>(best - 2, 7);
        Put(w.bits, main[static_cast<size_t>(256 + slot * 8 + static_cast<int>(header))]);
        if (header == 7) Put(w.bits, lengths[best - 9]);
        if (repeat < 0) {
            const int extra = SlotExtra(slot);
            const uint32_t footer = offset + 2 - SlotBase(slot);
            if (type == 2 && extra >= 3) {
                w.bits.Put(footer >> 3, extra - 3);
                Put(w.bits, aligned_codes[footer & 7]);
            } else {
                w.bits.Put(footer, extra);
            }
            w.r[2] = w.r[1];
            w.r[1] = w.r[0];
            w.r[0] = offset;
        } else if (repeat == 1) {
            std::swap(w.r[0], w.r[1]);
        } else if (repeat == 2) {
            std::swap(w.r[0], w.r[2]);
        }
        at += best;
        frame_end(at);
    }
}

// --- The cabinet ---------------------------------------------------------

void Put16(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

void Put32(std::vector<uint8_t>& out, uint32_t value) {
    Put16(out, value & 0xFFFF);
    Put16(out, value >> 16);
}

uint32_t Sum(const uint8_t* data, size_t size, uint32_t sum) {
    size_t i = 0;
    for (; i + 4 <= size; i += 4) {
        sum ^= static_cast<uint32_t>(data[i]) | static_cast<uint32_t>(data[i + 1]) << 8 |
               static_cast<uint32_t>(data[i + 2]) << 16 | static_cast<uint32_t>(data[i + 3]) << 24;
    }
    uint32_t tail = 0;
    for (; i < size; ++i) tail = tail << 8 | data[i];
    return sum ^ tail;
}

struct Entry {
    std::string name;
    uint32_t offset;
    uint32_t size;
    uint16_t folder;
};

// A cabinet of two folders: `lzx` as written above, cut into a data block
// per frame, each with its checksum, and `stored` as one block without one.
// With `carried`, each block but the last ends that many bytes before its
// frame's bits do, so they run on into the next block; `flip`, when not
// past the stream, is a byte of it changed after the checksums are taken.
std::vector<uint8_t> Cabinet(const Writer& lzx, const std::vector<uint32_t>& frame_sizes,
                             const std::vector<uint8_t>& stored, const std::vector<Entry>& files,
                             size_t carried = 0, size_t flip = SIZE_MAX) {
    std::vector<uint8_t> names;
    for (const Entry& file : files) {
        names.resize(names.size() + 16);
        names.insert(names.end(), file.name.begin(), file.name.end());
        names.push_back(0);
    }
    const uint32_t files_at = 36 + 2 * 8;
    const uint32_t lzx_at = files_at + static_cast<uint32_t>(names.size());
    const uint32_t lzx_size = static_cast<uint32_t>(lzx.bits.out.size() + 8 * frame_sizes.size());
    const uint32_t stored_at = lzx_at + lzx_size;
    const uint32_t total = stored_at + 8 + static_cast<uint32_t>(stored.size());

    std::vector<uint8_t> cab;
    for (char c : std::string("MSCF")) cab.push_back(static_cast<uint8_t>(c));
    Put32(cab, 0);
    Put32(cab, total);
    Put32(cab, 0);
    Put32(cab, files_at);
    Put32(cab, 0);
    cab.push_back(3);
    cab.push_back(1);
    Put16(cab, 2);
    Put16(cab, static_cast<uint32_t>(files.size()));
    Put16(cab, 0);
    Put16(cab, 0);
    Put16(cab, 0);
    Put32(cab, lzx_at);
    Put16(cab, static_cast<uint32_t>(frame_sizes.size()));
    Put16(cab, 3 | kWindowBits << 8);
    Put32(cab, stored_at);
    Put16(cab, 1);
    Put16(cab, 0);
    size_t at = 0;
    for (const Entry& file : files) {
        uint8_t* entry = names.data() + at;
        std::vector<uint8_t> fixed;
        Put32(fixed, file.size);
        Put32(fixed, file.offset);
        Put16(fixed, file.folder);
        Put16(fixed, 0);
        Put16(fixed, 0);
        Put16(fixed, 0x20);
        std::copy(fixed.begin(), fixed.end(), entry);
        at += 16 + file.name.size() + 1;
    }
    cab.insert(cab.end(), names.begin(), names.end());
    size_t start = 0;
    for (size_t f = 0; f < frame_sizes.size(); ++f) {
        const size_t end = f + 1 < frame_sizes.size() ? lzx.frame_ends[f] - carried : lzx.frame_ends[f];
        std::vector<uint8_t> sizes;
        Put16(sizes, static_cast<uint32_t>(end - start));
        Put16(sizes, frame_sizes[f]);
        Put32(cab, Sum(sizes.data(), 4, Sum(lzx.bits.out.data() + start, end - start, 0)));
        cab.insert(cab.end(), sizes.begin(), sizes.end());
        cab.insert(cab.end(), lzx.bits.out.begin() + static_cast<std::ptrdiff_t>(start),
                   lzx.bits.out.begin() + static_cast<std::ptrdiff_t>(end));
        if (flip >= start && flip < end) cab[cab.size() - (end - flip)] ^= 0x10;
        start = end;
    }
    Put32(cab, 0);
    Put16(cab, static_cast<uint32_t>(stored.size()));
    Put16(cab, static_cast<uint32_t>(stored.size()));
    cab.insert(cab.end(), stored.begin(), stored.end());
    return cab;
}

void Write(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

using Contents = std::map<std::string, std::vector<uint8_t>>;

bool Read(const fs::path& path, Contents& contents, std::string& error) {
    HAL::Cabinet::Archive archive;
    if (!HAL::Cabinet::Open(path.string(), archive, error)) return false;
    return HAL::Cabinet::Extract(
        archive,
        [&](const HAL::Cabinet::File& file, uint64_t at, const uint8_t* data, size_t size) {
            std::vector<uint8_t>& bytes = contents[file.name];
            if (at != bytes.size()) {
                error = file.name + "'s pieces are not in order";
                return false;
            }
            bytes.insert(bytes.end(), data, data + size);
            return true;
        },
        error);
}

} // namespace

// A cabinet written here, of an LZX folder and a stored one, reads back file
// for file: the LZX folder's three frames through each kind of block, matches
// round the window's end, and x86 CALL operands (E8) turned back from
// absolute to relative where the rules say and nowhere else; files in a
// subfolder and empty ones; the same stream decodes the same given to the
// decoder a few bytes at a time, and with frames running on into the next
// block; a damaged data block is caught by its sum, nothing decoded from it
// handed over; and a frame after a short one and a file larger than its
// folder are refused.
bool CheckCabinet() {
    // Text from a few words in a fixed order: matches near and far.
    const char* words[] = {"castle ", "villager ", "wood ", "gold ", "stone ", "food ", "monk ",
                           "trebuchet ", "a ", "the ", "of ", "and ", "\n"};
    std::vector<uint8_t> plain;
    uint32_t seed = 12345;
    while (plain.size() < 2 * kFrame + 4464) {
        seed = seed * 1103515245u + 12345u;
        const char* word = words[(seed >> 16) % 13];
        for (const char* c = word; *c != 0 && plain.size() < 2 * kFrame + 4464; ++c) {
            plain.push_back(static_cast<uint8_t>(*c));
        }
    }
    // E8 operands: the stream holds `stored`, and reading gives `read`. An
    // operand from minus its position up to the file size is absolute and is
    // turned back to relative; any other is left alone, as is one in a
    // frame's last 10 bytes.
    std::vector<uint8_t> stream = plain;
    struct Call {
        uint32_t at;
        int32_t stored;
        int32_t read;
    };
    const Call calls[] = {
        {2000, 100, 100 - 2000},                     // absolute, ahead: relative back
        {3000, -5, -5 + kIntelSize},                 // negative: from the file's end
        {4000, kIntelSize, kIntelSize},              // past the file: left alone
        {5000, -6000, -6000},                        // before the start: left alone
        {kFrame - 8, 77, 77},                        // in a frame's last 10 bytes: left alone
        {kFrame + 1000, 40000, 40000 - int32_t(kFrame + 1000)},  // positions run on across frames
    };
    std::vector<uint8_t> expected = plain;
    for (const Call& call : calls) {
        for (int i = 0; i < 4; ++i) {
            stream[call.at + 1 + static_cast<uint32_t>(i)] = static_cast<uint8_t>(uint32_t(call.stored) >> (8 * i));
            expected[call.at + 1 + static_cast<uint32_t>(i)] = static_cast<uint8_t>(uint32_t(call.read) >> (8 * i));
        }
        stream[call.at] = 0xE8;
        expected[call.at] = 0xE8;
    }

    Writer lzx;
    lzx.main_lengths.assign(256 + kSlots * 8, 0);
    for (size_t s = 0; s < 256; ++s) lzx.main_lengths[s] = 9;
    for (size_t s = 256; s < 256 + kUsedSlots * 8; ++s) lzx.main_lengths[s] = 8;
    lzx.length_lengths.assign(249, 8);
    for (size_t s = 0; s < 7; ++s) lzx.length_lengths[s] = 7;
    lzx.main_previous.assign(lzx.main_lengths.size(), 0);
    lzx.length_previous.assign(lzx.length_lengths.size(), 0);
    lzx.bits.Put(1, 1);
    lzx.bits.Put(static_cast<uint32_t>(kIntelSize) >> 16, 16);
    lzx.bits.Put(static_cast<uint32_t>(kIntelSize) & 0xFFFF, 16);
    const uint32_t size = static_cast<uint32_t>(stream.size());
    PutBlock(lzx, stream, 0, 1001, 3);
    PutBlock(lzx, stream, 1001, 40000, 1);
    PutBlock(lzx, stream, 40000, 41000, 2);
    PutBlock(lzx, stream, 41000, 41501, 3);
    PutBlock(lzx, stream, 41501, size, 2);
    lzx.bits.Align();
    lzx.frame_ends.push_back(lzx.bits.out.size());  // the last, short frame

    const std::string note = "a file stored as it is\n";
    const std::vector<uint8_t> stored(note.begin(), note.end());
    const std::vector<Entry> files = {
        {"a.bin", 0, 30000, 0},
        {"FOLDER\\b.bin", 30000, size - 30000, 0},
        {"empty", 0, 0, 0},
        {"note.txt", 0, static_cast<uint32_t>(stored.size()), 1},
    };
    const std::vector<uint8_t> cab = Cabinet(lzx, {kFrame, kFrame, size - 2 * kFrame}, stored, files);

    std::error_code code;
    const fs::path root = fs::temp_directory_path(code) / "openaok-cabinet-check";
    fs::remove_all(root, code);
    fs::create_directories(root, code);
    Write(root / "good.cab", cab);
    std::vector<uint8_t> damaged = cab;
    damaged[cab.size() - stored.size() - 8 - 100] ^= 0x10;
    Write(root / "damaged.cab", damaged);
    // The first block says it unpacks to fewer bytes than a frame, so a frame
    // follows a short one.
    Write(root / "short.cab", Cabinet(lzx, {100, kFrame, size - 2 * kFrame}, stored, files));
    // A file says it is larger than the folder's blocks could ever hold.
    std::vector<Entry> huge = files;
    huge[1].size = 0xFFFFFFF0u;
    Write(root / "huge.cab", Cabinet(lzx, {kFrame, kFrame, size - 2 * kFrame}, stored, huge));
    // Each frame's last bits in the next block, and then the first frame's
    // last bytes damaged there: no byte of that frame may be handed over.
    const size_t carried = 6;
    Write(root / "carried.cab", Cabinet(lzx, {kFrame, kFrame, size - 2 * kFrame}, stored, files, carried));
    Write(root / "carried-damaged.cab", Cabinet(lzx, {kFrame, kFrame, size - 2 * kFrame}, stored, files, carried,
                                                lzx.frame_ends[0] - carried / 2));

    std::string verdict;
    Contents contents;
    std::string error;
    if (!Read(root / "good.cab", contents, error)) {
        verdict = "the cabinet cannot be read: " + error;
    } else if (contents.size() != 4 || contents.count("FOLDER/b.bin") == 0 || contents.count("empty") == 0 ||
               !contents["empty"].empty()) {
        verdict = "its files are not all there, by the names stored, with / between folders";
    } else {
        std::vector<uint8_t> joined = contents["a.bin"];
        joined.insert(joined.end(), contents["FOLDER/b.bin"].begin(), contents["FOLDER/b.bin"].end());
        if (joined.size() != expected.size()) {
            verdict = "the LZX folder's files are not their sizes";
        } else if (contents["note.txt"] != stored) {
            verdict = "the stored folder's file is not as stored";
        } else {
            size_t wrong = 0;
            while (wrong < joined.size() && joined[wrong] == expected[wrong]) ++wrong;
            for (const Call& call : calls) {
                if (verdict.empty() && wrong >= call.at && wrong < call.at + 5) {
                    verdict = "an E8 operand at " + std::to_string(call.at) + " is not turned back as it should be";
                }
            }
            if (verdict.empty() && wrong != joined.size()) {
                verdict = "the LZX folder decodes wrong from byte " + std::to_string(wrong);
            }
        }
    }
    // The LZX stream again, its bytes given to the decoder one to three at a
    // time, so its input runs dry at every place in a frame.
    if (verdict.empty()) {
        size_t given = 0;
        size_t stretch = 0;
        HAL::Lzx::Decoder decoder;
        HAL::Lzx::Begin(decoder, kWindowBits, [&](std::vector<uint8_t>& input) {
            if (given == lzx.bits.out.size()) return false;
            const size_t n = std::min<size_t>(1 + stretch++ % 3, lzx.bits.out.size() - given);
            input.insert(input.end(), lzx.bits.out.begin() + static_cast<std::ptrdiff_t>(given),
                         lzx.bits.out.begin() + static_cast<std::ptrdiff_t>(given + n));
            given += n;
            return true;
        });
        std::vector<uint8_t> decoded(size);
        for (uint32_t at = 0; at < size && verdict.empty(); at += kFrame) {
            if (!HAL::Lzx::DecodeFrame(decoder, decoded.data() + at, std::min(kFrame, size - at))) {
                verdict = std::string("the LZX stream given a few bytes at a time cannot be read: ") + decoder.error;
            }
        }
        if (verdict.empty() && decoded != expected) {
            verdict = "the LZX stream given a few bytes at a time decodes wrong";
        }
    }

    if (Contents carried_contents; verdict.empty() && (!Read(root / "carried.cab", carried_contents, error) ||
                                                       carried_contents != contents)) {
        verdict = "a frame whose bits run on into the next block is not read as it is";
    }
    if (Contents ignored; verdict.empty() && (Read(root / "carried-damaged.cab", ignored, error) ||
                                              error.find("checksum") == std::string::npos ||
                                              !ignored["a.bin"].empty())) {
        verdict = "a frame read on into a damaged block is handed over";
    }

    // Each damaged cabinet is read into contents of its own.
    if (Contents ignored; verdict.empty() && (Read(root / "damaged.cab", ignored, error) ||
                                              error.find("checksum") == std::string::npos)) {
        verdict = "a damaged data block is not caught by its checksum";
    }
    if (Contents ignored; verdict.empty() && (Read(root / "short.cab", ignored, error) ||
                                              error.find("follows a short one") == std::string::npos)) {
        verdict = "a frame after a short one is decoded";
    }
    if (Contents ignored; verdict.empty() && (Read(root / "huge.cab", ignored, error) ||
                                              error.find("larger than its folder") == std::string::npos)) {
        verdict = "a file larger than its folder can hold is not refused before decoding";
    }
    fs::remove_all(root, code);
    std::printf("cabinet=%s\n", verdict.empty() ? "ok" : verdict.c_str());
    return verdict.empty();
}

} // namespace Verify
