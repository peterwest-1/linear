#include <cstdio>

#include "image_io.h"

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: lineart <target-image>\n");
        return 1;
    }

    Image target;
    if (!loadImage(argv[1], target))
    {
        std::fprintf(stderr, "failed to load '%s'\n", argv[1]);
        return 1;
    }

    std::printf("loaded %s: %dx%d\n", argv[1], target.w, target.h);
    return 0;
}
