#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// Decoder for LZX, the compression of the CD's cabinet (EMPIRES2.CAB), as a
// cabinet stores it: one stream per cabinet folder, a window of 2^15 to 2^21
// bytes, output in frames of 32768 bytes (the last may be shorter), the input
// realigned to 16 bits after each frame, and x86 CALL (0xE8) operands turned
// back from absolute to relative in the first 32768 frames.
namespace HAL::Lzx {

// Appends the stream's next stretch of compressed bytes (a cabinet's next
// data block) to `input`; false when there are no more, or they cannot be read.
using Source = std::function<bool(std::vector<uint8_t>& input)>;

constexpr uint32_t kFrameSize = 32768;
constexpr int kMinWindowBits = 15;
constexpr int kMaxWindowBits = 21;

// A canonical Huffman code. `fast` maps the next kFastBits input bits to
// (symbol << 5) | length for codes that short, or 0; longer codes are found
// through `count` and `symbols` (ordered by length, then symbol).
struct Tree {
    uint16_t count[17] = {};
    std::vector<uint16_t> symbols;
    std::vector<uint16_t> fast;
    bool empty = true;
};

// One stream's state between frames: the window, the trees and their code
// lengths (each block's lengths are sent as changes to the last block's), the
// three repeated offsets, the block in progress and the input's bit position.
struct Decoder {
    uint32_t window_size = 0;
    uint32_t window_pos = 0;
    std::vector<uint8_t> window;
    uint32_t main_elements = 0;
    uint32_t r[3] = {1, 1, 1};

    std::vector<uint8_t> main_lengths;
    std::vector<uint8_t> length_lengths;
    uint8_t aligned_lengths[8] = {};
    Tree main_tree;
    Tree length_tree;
    Tree aligned_tree;

    int block_type = 0;
    uint32_t block_length = 0;
    uint32_t block_remaining = 0;

    bool header_read = false;
    bool intel_started = false;
    int32_t intel_size = 0;      // the E8 translation's file size; 0 turns it off
    uint64_t output_total = 0;   // bytes decoded so far
    uint32_t frame_index = 0;

    // The input: 16-bit little-endian words, read from their top bit down.
    // `bits` holds `bit_count` unread bits at its top. While an uncompressed
    // block is read, `bit_count` is 0 and bytes come straight from `in_pos`.
    // `input` holds what `source` has given and not yet been read, and a few
    // bytes before it; `in` and `in_size` are its data and size.
    Source source;
    std::vector<uint8_t> input;
    bool input_ended = false;
    const uint8_t* in = nullptr;
    size_t in_size = 0;
    size_t in_pos = 0;
    uint32_t bits = 0;
    int bit_count = 0;

    const char* error = nullptr;
};

// Starts decoding a stream whose compressed bytes come from `source` as they
// are needed, with a window of 2^window_bits bytes.
bool Begin(Decoder& decoder, int window_bits, Source source);

// Asks the source for its next stretch now, before the decoding needs it.
// False if it has no more.
bool ReadAhead(Decoder& decoder);

// Decodes the next frame, `size` bytes (kFrameSize, or less for the last),
// into `out`. False, with `decoder.error` set, if the input is not valid LZX.
bool DecodeFrame(Decoder& decoder, uint8_t* out, uint32_t size);

} // namespace HAL::Lzx
