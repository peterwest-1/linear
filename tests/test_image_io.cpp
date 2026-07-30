#include <gtest/gtest.h>

#include <cmath>
#include <string>

#include "image_io.h"

namespace
{
    std::string asset(const char *name) { return std::string(LINEAR_ASSET_DIR) + "/" + name; }
    std::string tmp(const char *name) { return std::string(LINEAR_TMP_DIR) + "/" + name; }
}

TEST(ImageIO, LoadsKnownDimensions)
{
    Image img;
    ASSERT_TRUE(loadImage(asset("t1_shapes.png").c_str(), img));
    EXPECT_EQ(img.w, 192);
    EXPECT_EQ(img.h, 192);
    EXPECT_EQ(img.px.size(), 192u * 192u);
}

TEST(ImageIO, LoadFailsOnMissingFile)
{
    Image img;
    EXPECT_FALSE(loadImage(asset("does_not_exist.png").c_str(), img));
}

// The round-trip-with-inversion test from the spec. A plain save-then-load round trip
// would still pass if the loader were copying raw file bytes without decoding them;
// inverting in the middle forces the values through the whole pipeline.
TEST(ImageIO, RoundTripThroughInversion)
{
    Image original;
    ASSERT_TRUE(loadImage(asset("t1_shapes.png").c_str(), original));

    Image inverted = original;
    for (float &v : inverted.px)
        v = 1.0f - v;

    const std::string path = tmp("test_inverted.png");
    ASSERT_TRUE(savePNG(path.c_str(), inverted));

    Image reloaded;
    ASSERT_TRUE(loadImage(path.c_str(), reloaded));
    ASSERT_EQ(reloaded.w, original.w);
    ASSERT_EQ(reloaded.h, original.h);

    // Compare at the 8-bit level rather than in floats. `1.0f - v` cancels for values
    // near 1 (1.0f - 254/255f lands a whole ulp-cluster away from 1/255f), so a float
    // comparison would be testing fp rounding, not the I/O pipeline. The codes are
    // exact: an inverted code-c pixel must come back as 255-c.
    for (size_t i = 0; i < original.px.size(); ++i)
    {
        const long src = std::lround(original.px[i] * 255.0f);
        const long got = std::lround(reloaded.px[i] * 255.0f);
        ASSERT_EQ(got, 255 - src) << "at pixel " << i;
    }

    // Guard against a degenerate image making the assertion above vacuous.
    bool varies = false;
    for (size_t i = 1; i < original.px.size() && !varies; ++i)
        varies = original.px[i] != original.px[0];
    EXPECT_TRUE(varies) << "target image is uniform; inversion test proves nothing";
}

TEST(ImageIO, SaveClampsOutOfRangeValues)
{
    Image img;
    img.w = 2;
    img.h = 1;
    img.px = {-5.0f, 5.0f};

    const std::string path = tmp("test_clamp.png");
    ASSERT_TRUE(savePNG(path.c_str(), img));

    Image reloaded;
    ASSERT_TRUE(loadImage(path.c_str(), reloaded));
    EXPECT_FLOAT_EQ(reloaded.px[0], 0.0f);
    EXPECT_FLOAT_EQ(reloaded.px[1], 1.0f);
}
