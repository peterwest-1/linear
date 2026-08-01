#include "lines_export.h"

#include <cstdio>

#include "transform.h"

bool saveLines(const char *path, const std::vector<Line> &lines, int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;

    std::FILE *f = std::fopen(path, "wb");
    if (!f)
        return false;

    const NormalizeTransform t = NormalizeTransform::forImage(w, h);

    for (const Line &line : lines)
    {
        // Retired segments are not in the picture, so they are not in the file either
        // -- it describes what was drawn. The count is therefore an upper bound rather
        // than a guarantee; anything reading this back should take the line count from
        // the file rather than from the run's --lines.
        if (!line.active)
            continue;

        // %.6g rather than %f: these are normalised to [-1,1], so six significant
        // figures is well past float precision and keeps the file readable.
        if (std::fprintf(f, "%.6g %.6g %.6g %.6g %.6g %.6g\n",
                         (double)t.x(line.x0), (double)t.y(line.y0), (double)t.z(line.z0),
                         (double)t.x(line.x1), (double)t.y(line.y1), (double)t.z(line.z1)) < 0)
        {
            std::fclose(f);
            return false;
        }
    }

    // Checked, not ignored: a write failure on a full disk surfaces here rather than
    // as a silently truncated file.
    return std::fclose(f) == 0;
}
