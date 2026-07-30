#include "image_io.h"

#include <cmath>
#include <vector>

#include "stb_image.h"
#include "stb_image_write.h"

bool loadImage(const char *path, Image &out)
{
    int w = 0, h = 0, channels = 0;
    unsigned char *data = stbi_load(path, &w, &h, &channels, 1); // 1 = force grayscale
    if (!data)
        return false;

    out.w = w;
    out.h = h;
    out.px.resize((size_t)w * (size_t)h);

    const float inv = 1.0f / 255.0f;
    for (size_t i = 0; i < out.px.size(); ++i)
        out.px[i] = data[i] * inv;

    // stbi_load hands back malloc'd memory we own; the pixels are already copied.
    stbi_image_free(data);
    return true;
}

bool savePNG(const char *path, const Image &img)
{
    if (img.w <= 0 || img.h <= 0)
        return false;

    const size_t n = (size_t)img.w * (size_t)img.h;
    if (img.px.size() != n)
        return false;

    std::vector<unsigned char> bytes(n);
    for (size_t i = 0; i < n; ++i)
    {
        float v = img.px[i];
        v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        // lround, not truncation: truncating loses half a level on every pixel and
        // biases the whole image dark.
        bytes[i] = (unsigned char)std::lround(v * 255.0f);
    }

    return stbi_write_png(path, img.w, img.h, 1, bytes.data(), img.w) != 0;
}
