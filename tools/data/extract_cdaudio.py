#!/usr/bin/env python3
"""Finds the CD's audio tracks in a disc image beside the CD's files.

Reads the cue sheet in original_game_1999/ (a raw BIN/CUE image of the CD,
put there with the CD's files). Writes assets/extracted_data/cdaudio.json:

    {"tracks": [{"track": 2, "file": "...(Track 2).bin", "offset": 352800,
                 "bytes": 319923744, "swap": false}, ...]}

one entry per audio track, in the disc's order: the image file it is in
(relative to original_game_1999/), where its sound starts in that file
(INDEX 01, past the pregap), how many bytes of it there are, and whether its
16-bit samples are stored big-endian. The sound is Red Book audio: 44100 Hz,
16-bit, stereo. Nothing is copied: the game streams it from the image.

With no cue sheet, or one whose files are not there, the table is empty and a
game plays the MP3 playlist instead.

Usage:  python3 tools/data/extract_cdaudio.py
"""

import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamedata  # noqa: E402

CD = os.path.join(gamedata.ROOT, 'original_game_1999')
OUT = gamedata.path('cdaudio.json')

SECTOR = 2352            # bytes in a raw CD sector, audio or data
FRAMES_PER_SECOND = 75   # sectors per second of Red Book audio

# Byte order: a MOTOROLA file is big-endian. A BINARY one is measured, as some
# rips store it big-endian too. Read in the right order, music is quieter than
# in the wrong one, which is noise near half of full scale.
PROBE_WINDOW = 8192      # bytes in each window looked at
PROBE_COUNT = 16         # windows spread over the track
MIN_LEVEL = 32768 // 4   # below this mean magnitude the track is too quiet to judge


def msf(text):
    """'mm:ss:ff' as a count of sectors."""
    minutes, seconds, frames = (int(part) for part in text.split(':'))
    return (minutes * 60 + seconds) * FRAMES_PER_SECOND + frames


def parse_cue(text):
    """[(file, track number, type, {index: sector})] in the sheet's order."""
    tracks = []
    current_file = None
    for line in text.splitlines():
        words = line.strip()
        match = re.match(r'FILE\s+"(.+)"\s+(\S+)$', words, re.I) or \
            re.match(r'FILE\s+(\S+)\s+(\S+)$', words, re.I)
        if match:
            current_file = (match.group(1), match.group(2).upper())
            continue
        match = re.match(r'TRACK\s+(\d+)\s+(\S+)', words, re.I)
        if match and current_file is not None:
            tracks.append({'file': current_file, 'track': int(match.group(1)),
                           'type': match.group(2).upper(), 'index': {}})
            continue
        match = re.match(r'INDEX\s+(\d+)\s+(\d+:\d+:\d+)', words, re.I)
        if match and tracks:
            tracks[-1]['index'][int(match.group(1))] = msf(match.group(2))
    return tracks


def needs_swap(fh, offset, length):
    """Whether the track's samples are stored big-endian."""
    if length < PROBE_WINDOW * 2:
        return False
    stride = (length - PROBE_WINDOW) // PROBE_COUNT
    little = big = count = 0
    for probe in range(PROBE_COUNT):
        fh.seek(offset + (stride * probe & ~1))
        window = fh.read(PROBE_WINDOW)
        for i in range(0, len(window) - 1, 2):
            le = int.from_bytes(window[i:i + 2], 'little', signed=True)
            be = int.from_bytes(window[i:i + 2], 'big', signed=True)
            little += abs(le)
            big += abs(be)
            count += 1
    if count == 0 or little // count < MIN_LEVEL:
        return False
    # The right order is the quieter one; the wrong one is always noise.
    return big < little


def find_cue():
    if not os.path.isdir(CD):
        return None
    sheets = sorted(e for e in os.listdir(CD) if e.lower().endswith('.cue'))
    return os.path.join(CD, sheets[0]) if sheets else None


def file_in_cd(name):
    """The image file a cue sheet names, beside it, in any case."""
    for entry in os.listdir(CD):
        if entry.lower() == os.path.basename(name).lower():
            return entry
    return None


def audio_tracks(cue_path):
    with open(cue_path, encoding='latin-1') as fh:
        sheet = parse_cue(fh.read())
    tracks = []
    for i, entry in enumerate(sheet):
        (name, kind), index = entry['file'], entry['index']
        if entry['type'] != 'AUDIO' or kind not in ('BINARY', 'MOTOROLA') or 1 not in index:
            continue
        found = file_in_cd(name)
        if found is None:
            continue
        size = os.path.getsize(os.path.join(CD, found))
        start = index[1] * SECTOR
        # A track runs to the next one in the same file (to its pregap, if it
        # has one), or to the file's end.
        end = size
        if i + 1 < len(sheet) and sheet[i + 1]['file'] == entry['file']:
            following = sheet[i + 1]['index']
            end = min(size, following.get(0, following.get(1, size // SECTOR)) * SECTOR)
        if end <= start:
            continue
        with open(os.path.join(CD, found), 'rb') as image:
            swap = kind == 'MOTOROLA' or needs_swap(image, start, end - start)
        tracks.append({'track': entry['track'], 'file': found, 'offset': start,
                       'bytes': end - start, 'swap': swap})
    return tracks


def main():
    cue = find_cue()
    tracks = audio_tracks(cue) if cue is not None else []
    with open(OUT, 'w', encoding='utf-8', newline='\n') as fh:
        json.dump({'tracks': tracks}, fh, indent=1)
        fh.write('\n')
    if tracks:
        seconds = sum(t['bytes'] for t in tracks) // (SECTOR * FRAMES_PER_SECOND)
        print('wrote %s: %d audio track%s, %d:%02d' % (OUT, len(tracks), '' if len(tracks) == 1 else 's',
                                                    seconds // 60, seconds % 60))
    else:
        print('wrote %s: no CD audio (no disc image in original_game_1999/)' % OUT)


if __name__ == '__main__':
    main()
