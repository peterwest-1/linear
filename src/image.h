#pragma once

#include <vector>

struct Image
{
    int w = 0, h = 0;

    // w*h, 0.0 = black, 1.0 = white
    std::vector<float> px;
};
