#pragma once

#include "image.h"

// Loads any format stb understands, forced to a single grayscale channel.
bool loadImage(const char *path, Image &out);

// Writes 8-bit grayscale PNG. Values outside [0,1] are clamped, not wrapped.
bool savePNG(const char *path, const Image &img);
