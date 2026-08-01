#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "lines_export.h"
#include "transform.h"

namespace
{
    std::string tmp(const char *name) { return std::string(LINEAR_TMP_DIR) + "/" + name; }

    std::vector<std::vector<float>> readRows(const std::string &path)
    {
        std::vector<std::vector<float>> rows;
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line))
        {
            if (line.empty())
                continue;
            std::vector<float> row;
            const char *p = line.c_str();
            char *end = nullptr;
            for (;;)
            {
                const float v = std::strtof(p, &end);
                if (end == p)
                    break;
                row.push_back(v);
                p = end;
            }
            rows.push_back(row);
        }
        return rows;
    }

    Line makeLine(float x0, float y0, float z0, float x1, float y1, float z1)
    {
        Line l;
        l.x0 = x0; l.y0 = y0; l.z0 = z0;
        l.x1 = x1; l.y1 = y1; l.z1 = z1;
        return l;
    }
}

TEST(LinesExport, WritesSixValuesPerSegment)
{
    const std::vector<Line> lines = {
        makeLine(0.0f, 0.0f, 0.0f, 191.0f, 191.0f, 0.0f),
        makeLine(10.0f, 20.0f, -30.0f, 40.0f, 50.0f, 60.0f),
    };
    const std::string path = tmp("export_basic.txt");
    ASSERT_TRUE(saveLines(path.c_str(), lines, 192, 192));

    const auto rows = readRows(path);
    ASSERT_EQ(rows.size(), 2u);
    for (const auto &row : rows)
        EXPECT_EQ(row.size(), 6u);
}

// The whole point of the file is that it can go straight into a vertex buffer, which
// means the coordinates have to already be normalised.
TEST(LinesExport, CornerSegmentLandsOnTheCubeCorners)
{
    const std::vector<Line> lines = {makeLine(0.0f, 0.0f, 0.0f, 191.0f, 191.0f, 0.0f)};
    const std::string path = tmp("export_corners.txt");
    ASSERT_TRUE(saveLines(path.c_str(), lines, 192, 192));

    const auto rows = readRows(path);
    ASSERT_EQ(rows.size(), 1u);
    ASSERT_EQ(rows[0].size(), 6u);

    EXPECT_NEAR(rows[0][0], -1.0f, 1e-5f); // x0
    EXPECT_NEAR(rows[0][1], 1.0f, 1e-5f);  // y0 -- flipped, top of image
    EXPECT_NEAR(rows[0][2], 0.0f, 1e-5f);  // z0
    EXPECT_NEAR(rows[0][3], 1.0f, 1e-5f);  // x1
    EXPECT_NEAR(rows[0][4], -1.0f, 1e-5f); // y1
}

TEST(LinesExport, MatchesTheTransformItClaimsToUse)
{
    const int w = 200, h = 120;
    const std::vector<Line> lines = {makeLine(17.0f, 3.0f, -44.0f, 180.0f, 99.0f, 25.0f)};
    const std::string path = tmp("export_matches.txt");
    ASSERT_TRUE(saveLines(path.c_str(), lines, w, h));

    const auto rows = readRows(path);
    ASSERT_EQ(rows.size(), 1u);

    const NormalizeTransform t = NormalizeTransform::forImage(w, h);
    EXPECT_NEAR(rows[0][0], t.x(17.0f), 1e-5f);
    EXPECT_NEAR(rows[0][1], t.y(3.0f), 1e-5f);
    EXPECT_NEAR(rows[0][2], t.z(-44.0f), 1e-5f);
    EXPECT_NEAR(rows[0][3], t.x(180.0f), 1e-5f);
    EXPECT_NEAR(rows[0][4], t.y(99.0f), 1e-5f);
    EXPECT_NEAR(rows[0][5], t.z(25.0f), 1e-5f);
}

// Lines are allowed to run off the canvas, so the file is not required to stay
// inside [-1,1] -- but anything on the canvas must be.
TEST(LinesExport, OnCanvasSegmentsStayInsideTheUnitRange)
{
    std::vector<Line> lines;
    for (int i = 0; i < 40; ++i)
    {
        const float f = (float)i / 39.0f;
        lines.push_back(makeLine(f * 255.0f, (1.0f - f) * 255.0f, 0.0f,
                                 (1.0f - f) * 255.0f, f * 255.0f, 0.0f));
    }
    const std::string path = tmp("export_range.txt");
    ASSERT_TRUE(saveLines(path.c_str(), lines, 256, 256));

    for (const auto &row : readRows(path))
    {
        ASSERT_EQ(row.size(), 6u);
        for (int k = 0; k < 6; ++k)
            EXPECT_LE(std::fabs(row[(size_t)k]), 1.0f + 1e-5f);
    }
}

TEST(LinesExport, EmptyLineSetWritesAnEmptyFile)
{
    const std::string path = tmp("export_empty.txt");
    ASSERT_TRUE(saveLines(path.c_str(), {}, 64, 64));
    EXPECT_TRUE(readRows(path).empty());
}

TEST(LinesExport, RejectsDegenerateDimensionsAndUnwritablePaths)
{
    const std::vector<Line> lines = {makeLine(0, 0, 0, 1, 1, 0)};
    EXPECT_FALSE(saveLines(tmp("export_bad.txt").c_str(), lines, 0, 64));
    EXPECT_FALSE(saveLines(tmp("export_bad.txt").c_str(), lines, 64, -1));
    EXPECT_FALSE(saveLines("/no/such/directory/export.txt", lines, 64, 64));
}
