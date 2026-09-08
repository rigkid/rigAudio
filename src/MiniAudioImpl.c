/* Single TU for the miniaudio implementation (C keeps it out of C++ warning scope). */
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "miniaudio.h"
