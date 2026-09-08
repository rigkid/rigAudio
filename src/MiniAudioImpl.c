/* Single TU for the miniaudio implementation (C keeps it out of C++ warning scope).
 * Decoding stays on for AudioFile (WAV/FLAC/MP3); encoding and generation stay out. */
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "miniaudio.h"
