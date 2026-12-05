"""Makes the folder of game data the browser page plays from, from your own
copy of the game.

Copy the CD's files into original_game_1999/ (see the main README), then run:

    python3 web/package.py [--out DIR] [--no-sound]

It prepares the game's data as build.sh does, and writes DIR/OpenAoK-data/:
the game's data, laid out as the source tree is, with manifest.txt, every
file's checksum, size and path, by which the page fetches it
(tools/data/package_data.py). DIR is build-web by default, where
web/server.js serves it from. The movies are left out, since the page starts
the game without them; --no-sound leaves out the sound effects, narration and
music too, for a smaller download.

Everything it writes holds your copy of the game: keep it to machines and
networks of your own.
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, 'tools', 'data'))
import package_data  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--out', default=os.path.join(ROOT, 'build-web'),
                        help='where to write OpenAoK-data/')
    parser.add_argument('--no-sound', action='store_true',
                        help='leave out the sound effects, narration and music (about 120 MB): the game plays silent')
    args = parser.parse_args()

    package_data.prepare()
    folder = os.path.join(args.out, 'OpenAoK-data')
    packer = package_data.Packer(package_data.MOVIES + (package_data.SOUND if args.no_sound else []))
    packer.lay_out(folder)
    package_data.remove_apple_double(folder)
    print('==> ' + packer.summary(folder))
    print('Start the server with node web/server.js and open the address it prints.')


if __name__ == '__main__':
    main()
