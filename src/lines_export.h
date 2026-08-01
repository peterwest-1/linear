#pragma once

#include <vector>

#include "line.h"

// Writes one segment per line as "x0 y0 z0 x1 y1 z1", normalised to [-1,1] with the
// aspect ratio preserved (see NormalizeTransform), ready to load straight into a
// vertex buffer.
//
// The viewer does not read this file -- it takes segments from the optimiser in
// memory. It exists so a finished run can be inspected, diffed, or fed to some other
// renderer without rerunning the optimisation.
bool saveLines(const char *path, const std::vector<Line> &lines, int w, int h);
