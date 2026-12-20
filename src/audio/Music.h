#pragma once

// The music, streamed from the disc's GAME/SOUND/STREAM: OPEN at the menus,
// a civilisation's theme when it is chosen in the game setup screen (RANDOM
// for a random civ), CREDITS over the credits, WON1 or LOST when a game ends
// -- and in a game, the CD's audio tracks from a disc image beside the CD's
// files (CdAudio), in order and round again, as the original plays them from
// the disc. With no image, the playlist MUSIC1.MP3, MUSIC2.MP3, ... in the
// same folder, which the CD does not carry.
//
// Presentation only: nothing here reaches the simulation.
namespace Audio::Music {

void Menus();
void Credits();
void Game();
void Ended(bool won);
// The theme of dat civ `civ`, 0 for a random civ.
void Civ(int civ);

// The Options screen's music volume, 0 (off) to 10.
void SetVolume(int volume);

// Once a frame: keeps the track decoding, and moves the playlist on.
void Update();

} // namespace Audio::Music
