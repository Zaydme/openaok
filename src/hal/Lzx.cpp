#include "hal/Lzx.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace HAL::Lzx {

namespace {

constexpr int kBlockVerbatim = 1;
constexpr int kBlockAligned = 2;
constexpr int kBlockUncompressed = 3;

constexpr int kLiterals = 256;
constexpr int kPrimaryLengths = 7;      // a match's length header; 7 sends the rest in the length tree
constexpr int kMinMatch = 2;
constexpr int kLengthElements = 249;
constexpr int kPretreeElements = 20;
constexpr int kAlignedElements = 8;
constexpr int kMaxCodeBits = 16;
constexpr int kFastBits = 10;
constexpr int kPositionSlotsMax = 51;
// Room past a tree's lengths: a run in the pretree's coding may run past the
// last length it is meant for.
constexpr int kLengthSafety = 64;
constexpr uint32_t kIntelFrames = 32768;  // frames with E8 translation
constexpr uint32_t kIntelTail = 10;       // a frame's last bytes it leaves alone

// Position slots for each window size, 2^15 to 2^21.
constexpr int kPositionSlots[] = {30, 32, 34, 36, 38, 42, 50};

// Each position slot's extra bits and its first formatted offset.
struct Slots {
    uint8_t extra[kPositionSlotsMax] = {};
    uint32_t base[kPositionSlotsMax] = {};
};

constexpr Slots MakeSlots() {
    Slots slots;
    int bits = 0;
    for (int i = 0; i < kPositionSlotsMax; i += 2) {
        slots.extra[i] = static_cast<uint8_t>(bits);
        if (i + 1 < kPositionSlotsMax) slots.extra[i + 1] = static_cast<uint8_t>(bits);
        if (i != 0 && bits < 17) ++bits;
    }
    uint32_t base = 0;
    for (int i = 0; i < kPositionSlotsMax; ++i) {
        slots.base[i] = base;
        base += 1u << slots.extra[i];
    }
    return slots;
}

constexpr Slots kSlots = MakeSlots();

bool Fail(Decoder& d, const char* why) {
    d.error = why;
    return false;
}

// --- Input bits ----------------------------------------------------------

// Lets go of what lies before `in_pos`. AlignForBytes gives back at most
// the last word read into `bits`; this is called only before a word is read,
// or with `bits` empty, so that word is never let go.
void Compact(Decoder& d) {
    const size_t cut = std::min(d.in_pos, d.in_size);
    d.input.erase(d.input.begin(), d.input.begin() + static_cast<std::ptrdiff_t>(cut));
    d.in_pos -= cut;
    d.in = d.input.data();
    d.in_size = d.input.size();
}

// Asks the source for one more stretch; false, and the input ended, if it
// has none.
bool Pull(Decoder& d) {
    if (!d.input_ended && (!d.source || !d.source(d.input))) d.input_ended = true;
    d.in = d.input.data();
    d.in_size = d.input.size();
    return !d.input_ended;
}

// Asks the source for more until `want` bytes from `in_pos` are there or
// it has no more.
void Fetch(Decoder& d, size_t want) {
    if (d.input_ended || d.in_pos + want <= d.in_size) return;
    Compact(d);
    while (d.in_pos + want > d.in_size && Pull(d)) {
    }
}

// The next word when fewer than two bytes are at hand: asks the source for
// more, and reads zeros for what it does not have.
[[gnu::noinline]] uint32_t SlowWord(Decoder& d) {
    Fetch(d, 2);
    if (d.in_pos + 2 <= d.in_size) {
        return static_cast<uint32_t>(d.in[d.in_pos]) | static_cast<uint32_t>(d.in[d.in_pos + 1]) << 8;
    }
    return d.in_pos < d.in_size ? d.in[d.in_pos] : 0;
}

// Tops `bits` up to at least 17 bits. Past the input's end it reads zeros;
// Overrun tells whether any of those were used.
void Refill(Decoder& d) {
    while (d.bit_count <= 16) {
        uint32_t word;
        if (d.in_pos + 2 <= d.in_size) {
            word = static_cast<uint32_t>(d.in[d.in_pos]) | static_cast<uint32_t>(d.in[d.in_pos + 1]) << 8;
        } else {
            word = SlowWord(d);
        }
        d.in_pos += 2;
        d.bits |= word << (16 - d.bit_count);
        d.bit_count += 16;
    }
}

bool Overrun(const Decoder& d) {
    return d.in_pos > d.in_size + static_cast<size_t>(d.bit_count / 8);
}

uint32_t Peek(Decoder& d, int n) {
    Refill(d);
    return d.bits >> (32 - n);
}

void Skip(Decoder& d, int n) {
    d.bits <<= n;
    d.bit_count -= n;
}

uint32_t Read(Decoder& d, int n) {
    if (n == 0) return 0;
    const uint32_t value = Peek(d, n);
    Skip(d, n);
    return value;
}

// Leaves the bits for bytes: drops the rest of the current 16-bit word, and
// a whole word when already on one (an uncompressed block's 1 to 16 bits of
// padding), then reads bytes from where the bits stopped.
void AlignForBytes(Decoder& d) {
    const int partial = d.bit_count % 16;
    if (partial != 0) {
        Skip(d, partial);
    } else {
        Refill(d);
        Skip(d, 16);
    }
    d.in_pos -= static_cast<size_t>(d.bit_count / 8);
    d.bits = 0;
    d.bit_count = 0;
}

// --- Huffman trees -------------------------------------------------------

// Builds `tree` from `count` code lengths. All zero leaves it empty; lengths
// that claim more codes than there are make it fail.
bool Build(Tree& tree, const uint8_t* lengths, int count) {
    std::fill(std::begin(tree.count), std::end(tree.count), uint16_t{0});
    for (int s = 0; s < count; ++s) ++tree.count[lengths[s]];
    tree.count[0] = 0;
    tree.empty = true;
    int left = 1;
    for (int len = 1; len <= kMaxCodeBits; ++len) {
        left = (left << 1) - tree.count[len];
        if (left < 0) return false;
        if (tree.count[len] != 0) tree.empty = false;
    }
    uint16_t offsets[kMaxCodeBits + 2] = {};
    for (int len = 1; len <= kMaxCodeBits; ++len) {
        offsets[len + 1] = static_cast<uint16_t>(offsets[len] + tree.count[len]);
    }
    tree.symbols.assign(offsets[kMaxCodeBits + 1], 0);
    for (int s = 0; s < count; ++s) {
        if (lengths[s] != 0) tree.symbols[offsets[lengths[s]]++] = static_cast<uint16_t>(s);
    }
    // Codes of up to kFastBits bits, in a table indexed by the next bits.
    tree.fast.assign(size_t{1} << kFastBits, 0);
    uint32_t code = 0;
    size_t index = 0;
    for (int len = 1; len <= kFastBits; ++len) {
        for (int i = 0; i < tree.count[len]; ++i, ++index, ++code) {
            const uint16_t entry = static_cast<uint16_t>(tree.symbols[index] << 5 | len);
            const uint32_t first = code << (kFastBits - len);
            const uint32_t span = 1u << (kFastBits - len);
            for (uint32_t k = 0; k < span; ++k) tree.fast[first + k] = entry;
        }
        code <<= 1;
    }
    return true;
}

// The next symbol of `tree`, or -1 when the input holds no code of it.
int Decode(Decoder& d, const Tree& tree) {
    if (tree.empty) return -1;
    const uint32_t next = Peek(d, kMaxCodeBits);
    const uint16_t entry = tree.fast[next >> (kMaxCodeBits - kFastBits)];
    if (entry != 0) {
        Skip(d, entry & 31);
        return entry >> 5;
    }
    // Longer codes: canonical codes of each length follow the shorter ones.
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= kMaxCodeBits; ++len) {
        code |= static_cast<int>(next >> (kMaxCodeBits - len)) & 1;
        const int count = tree.count[len];
        if (code - count < first) {
            Skip(d, len);
            return tree.symbols[static_cast<size_t>(index + code - first)];
        }
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

// Reads lengths[first, last) as changes to the lengths there, coded with a
// pretree sent first: 0-16 change one length by that much (mod 17), 17 and
// 18 are runs of zeros, 19 a run of one changed length.
bool ReadLengths(Decoder& d, std::vector<uint8_t>& lengths, int first, int last) {
    uint8_t pre_lengths[kPretreeElements];
    for (uint8_t& len : pre_lengths) len = static_cast<uint8_t>(Read(d, 4));
    Tree pretree;
    if (!Build(pretree, pre_lengths, kPretreeElements)) return Fail(d, "a pretree's lengths are not a code");
    const int limit = static_cast<int>(lengths.size());
    auto changed = [&](int at, int by) {
        const int value = lengths[static_cast<size_t>(at)] - by;
        return static_cast<uint8_t>(value < 0 ? value + 17 : value);
    };
    for (int x = first; x < last;) {
        const int z = Decode(d, pretree);
        if (z < 0) return Fail(d, "a tree's lengths are not in its pretree");
        int run = 1;
        uint8_t value = 0;
        if (z == 17) {
            run = static_cast<int>(Read(d, 4)) + 4;
        } else if (z == 18) {
            run = static_cast<int>(Read(d, 5)) + 20;
        } else if (z == 19) {
            run = static_cast<int>(Read(d, 1)) + 4;
            const int by = Decode(d, pretree);
            if (by < 0 || by > 16) return Fail(d, "a run of lengths is not in its pretree");
            value = changed(x, by);
        } else {
            value = changed(x, z);
        }
        if (x + run > limit) return Fail(d, "a run of lengths runs past its tree");
        for (int i = 0; i < run; ++i) lengths[static_cast<size_t>(x++)] = value;
    }
    return true;
}

// --- Blocks --------------------------------------------------------------

bool ReadBlockHeader(Decoder& d) {
    // An uncompressed block of odd length is followed by a byte of padding.
    if (d.block_type == kBlockUncompressed && (d.block_length & 1) != 0) ++d.in_pos;

    d.block_type = static_cast<int>(Read(d, 3));
    const uint32_t high = Read(d, 16);
    const uint32_t low = Read(d, 8);
    d.block_length = high << 8 | low;
    d.block_remaining = d.block_length;

    switch (d.block_type) {
    case kBlockAligned:
        for (uint8_t& len : d.aligned_lengths) len = static_cast<uint8_t>(Read(d, 3));
        if (!Build(d.aligned_tree, d.aligned_lengths, kAlignedElements)) {
            return Fail(d, "an aligned offset tree's lengths are not a code");
        }
        [[fallthrough]];
    case kBlockVerbatim:
        if (!ReadLengths(d, d.main_lengths, 0, kLiterals)) return false;
        if (!ReadLengths(d, d.main_lengths, kLiterals, static_cast<int>(d.main_elements))) return false;
        if (!Build(d.main_tree, d.main_lengths.data(), static_cast<int>(d.main_elements))) {
            return Fail(d, "a main tree's lengths are not a code");
        }
        if (d.main_lengths[0xE8] != 0) d.intel_started = true;
        if (!ReadLengths(d, d.length_lengths, 0, kLengthElements)) return false;
        if (!Build(d.length_tree, d.length_lengths.data(), kLengthElements)) {
            return Fail(d, "a length tree's lengths are not a code");
        }
        return true;
    case kBlockUncompressed: {
        d.intel_started = true;
        AlignForBytes(d);
        Fetch(d, 12);
        if (d.in_pos + 12 > d.in_size) return Fail(d, "the input ends in an uncompressed block's header");
        for (uint32_t& offset : d.r) {
            const uint8_t* p = d.in + d.in_pos;
            offset = static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 |
                     static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
            d.in_pos += 4;
        }
        return true;
    }
    default:
        return Fail(d, "a block's type is not LZX's");
    }
}

// Copies a match of `length` bytes from `offset` back in the window.
bool CopyMatch(Decoder& d, uint32_t offset, uint32_t length) {
    if (offset == 0 || offset > d.window_size) return Fail(d, "a match's offset is outside the window");
    uint8_t* dest = d.window.data() + d.window_pos;
    if (offset <= d.window_pos) {
        const uint8_t* src = dest - offset;
        for (uint32_t i = 0; i < length; ++i) dest[i] = src[i];
    } else {
        // Back past the window's start, round to its end.
        uint32_t from = d.window_size - (offset - d.window_pos);
        for (uint32_t i = 0; i < length; ++i) {
            dest[i] = d.window[from];
            from = from + 1 == d.window_size ? 0 : from + 1;
        }
    }
    d.window_pos += length;
    return true;
}

// Decodes `run` bytes of a verbatim or aligned block into the window. A
// match may not run past them: a stream's matches stay inside their frame.
bool DecodeMatches(Decoder& d, uint32_t run, uint64_t frame_output) {
    const bool aligned = d.block_type == kBlockAligned;
    int64_t left = run;
    while (left > 0) {
        const int symbol = Decode(d, d.main_tree);
        if (symbol < 0) return Fail(d, "the input holds no code of the main tree");
        if (symbol < kLiterals) {
            d.window[d.window_pos++] = static_cast<uint8_t>(symbol);
            --left;
            continue;
        }
        const int element = symbol - kLiterals;
        uint32_t length = static_cast<uint32_t>(element & 7);
        if (length == kPrimaryLengths) {
            const int extra = Decode(d, d.length_tree);
            if (extra < 0) return Fail(d, "the input holds no code of the length tree");
            length += static_cast<uint32_t>(extra);
        }
        length += kMinMatch;

        const int slot = element >> 3;
        uint32_t offset = 0;
        if (slot > 2) {
            const int extra = kSlots.extra[slot];
            offset = kSlots.base[slot] - 2;
            if (aligned && extra >= 3) {
                if (extra > 3) offset += Read(d, extra - 3) << 3;
                const int low = Decode(d, d.aligned_tree);
                if (low < 0) return Fail(d, "the input holds no code of the aligned offset tree");
                offset += static_cast<uint32_t>(low);
            } else {
                offset += Read(d, extra);
            }
            d.r[2] = d.r[1];
            d.r[1] = d.r[0];
            d.r[0] = offset;
        } else if (slot == 0) {
            offset = d.r[0];
        } else if (slot == 1) {
            offset = d.r[1];
            d.r[1] = d.r[0];
            d.r[0] = offset;
        } else {
            offset = d.r[2];
            d.r[2] = d.r[0];
            d.r[0] = offset;
        }

        if (length > left) return Fail(d, "a match runs past its frame");
        if (offset > frame_output + (run - static_cast<uint64_t>(left)) + d.output_total) {
            return Fail(d, "a match reaches back before the stream's start");
        }
        if (!CopyMatch(d, offset, length)) return false;
        left -= length;
    }
    return true;
}

// Turns the frame's E8 operands back from absolute to relative addresses.
void UndoIntel(const Decoder& d, uint8_t* out, uint32_t size) {
    int64_t position = static_cast<int64_t>(d.output_total);
    uint32_t i = 0;
    while (i < size - kIntelTail) {
        if (out[i++] != 0xE8) {
            ++position;
            continue;
        }
        uint8_t* p = out + i;
        const int32_t absolute = static_cast<int32_t>(static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 |
                                                      static_cast<uint32_t>(p[2]) << 16 |
                                                      static_cast<uint32_t>(p[3]) << 24);
        if (absolute >= -position && absolute < d.intel_size) {
            const int64_t relative = absolute >= 0 ? absolute - position : int64_t{absolute} + d.intel_size;
            const uint32_t bits = static_cast<uint32_t>(relative);
            p[0] = static_cast<uint8_t>(bits);
            p[1] = static_cast<uint8_t>(bits >> 8);
            p[2] = static_cast<uint8_t>(bits >> 16);
            p[3] = static_cast<uint8_t>(bits >> 24);
        }
        i += 4;
        position += 5;
    }
}

} // namespace

bool Begin(Decoder& d, int window_bits, Source source) {
    d = Decoder{};
    if (window_bits < kMinWindowBits || window_bits > kMaxWindowBits) {
        return Fail(d, "the window's size is not one LZX has");
    }
    d.window_size = 1u << window_bits;
    d.window.assign(d.window_size, 0);
    d.main_elements = static_cast<uint32_t>(kLiterals + kPositionSlots[window_bits - kMinWindowBits] * 8);
    d.main_lengths.assign(d.main_elements + kLengthSafety, 0);
    d.length_lengths.assign(kLengthElements + kLengthSafety, 0);
    d.source = std::move(source);
    return true;
}

bool ReadAhead(Decoder& d) {
    return !d.input_ended && Pull(d);
}

bool DecodeFrame(Decoder& d, uint8_t* out, uint32_t size) {
    if (d.error != nullptr) return false;
    if (size == 0 || size > kFrameSize) return Fail(d, "a frame's size is not LZX's");
    // Only the last frame may be short: a frame after one would run past the
    // window's end.
    if (d.window_pos % kFrameSize != 0) return Fail(d, "a frame follows a short one");
    if (!d.header_read) {
        // Whether E8 translation is on, and for what file size.
        if (Read(d, 1) != 0) {
            const uint32_t high = Read(d, 16);
            const uint32_t low = Read(d, 16);
            d.intel_size = static_cast<int32_t>(high << 16 | low);
        }
        d.header_read = true;
    }

    const uint32_t frame_start = d.window_pos;
    uint32_t todo = size;
    while (todo > 0) {
        if (d.block_remaining == 0 && !ReadBlockHeader(d)) return false;
        const uint32_t run = std::min(d.block_remaining, todo);
        const uint64_t frame_output = d.window_pos - frame_start;
        todo -= run;
        d.block_remaining -= run;
        if (d.block_type == kBlockUncompressed) {
            Fetch(d, run);
            if (d.in_pos + run > d.in_size) return Fail(d, "the input ends in an uncompressed block");
            std::memcpy(d.window.data() + d.window_pos, d.in + d.in_pos, run);
            d.in_pos += run;
            d.window_pos += run;
        } else if (!DecodeMatches(d, run, frame_output)) {
            return false;
        }
        if (Overrun(d)) return Fail(d, "the input ends inside a frame");
    }

    std::memcpy(out, d.window.data() + frame_start, size);
    if (d.intel_started && d.intel_size != 0 && d.frame_index < kIntelFrames && size > kIntelTail) {
        UndoIntel(d, out, size);
    }
    d.output_total += size;
    ++d.frame_index;
    if (d.window_pos == d.window_size) d.window_pos = 0;

    // The next frame starts on a 16-bit word.
    if (d.bit_count % 16 != 0) Skip(d, d.bit_count % 16);
    return true;
}

} // namespace HAL::Lzx
