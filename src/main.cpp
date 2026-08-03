#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "image_io.h"
#include "lines_export.h"
#include "optimizer.h"

#ifdef LINEAR_HAVE_VIEWER
#include "viewer.h"
#endif

namespace
{
    struct Options
    {
        const char *targetPath = nullptr;
        OptimizerConfig cfg;
        long iters = 1000000;
        std::string out = "result";
        bool reference = false;
        bool view = false;
        int gpu = -1;
        bool alphaBlend = false;
        bool noRefit = false;
        // Only the viewer paces itself; a headless run has nobody watching it.
        long speed = 5000;
        int msaa = 8;
        // Viewer only, like speed and msaa: it eases the DRAWN positions, and a
        // headless run draws once at the end with nothing to ease from.
        float motionTau = 0.20f;
        float paperTint = 0.8f;
    };

    void usage()
    {
        std::fprintf(stderr,
                     "usage: lineart <target-image> [options]\n"
                     "\n"
                     "  --lines N     segment count      (default 4000)\n"
                     "  --iters N     trial count        (default 1000000)\n"
                     "  --ink F       density per stroke (default: derived from the\n"
                     "                target and the line count)\n"
                     "  --sigma F     mutation step, pixels (default: 1%% of the\n"
                     "                shorter side)\n"
                     "  --stroke F    placed stroke length, fraction of the shorter\n"
                     "                side (default 0.18; 0 = draw across the canvas)\n"
                     "  --hunger N    pixels weighed when placing a stroke (default 12,\n"
                     "                1 = place them uniformly at random)\n"
                     "  --white F     fit values >= F as paper white (default 0.95; 1 = off)\n"
                     "  --adapt       adapt sigma by the 1/5th rule (converges worse)\n"
                     "  --seed N      RNG seed           (default 12345)\n"
                     "  --out PREFIX  output prefix      (default \"result\")\n"
                     "  --reference   use the naive evaluator (for validation)\n"
                     "  --view        watch it converge in a window, and orbit it\n"
                     "  --gpu N       pick a specific device (default: automatic)\n"
                     "  --alpha-blend start the viewer on the 8-bit blend path (B toggles)\n"
                     "  --no-refit    orbit without re-aiming the fit at the new angle\n"
                     "  --speed N     viewer trials/sec, 0 unlimited (default 5000)\n"
                     "  --msaa N      viewer multisampling, 1 to disable (default 8)\n"
                     "  --motion F    viewer motion easing, seconds, 0 off (default 0.12)\n"
                     "  --paper F     viewer ink-on-paper tint, 0 greyscale (default 1)\n");
    }

    // Returns false on anything malformed -- a mistyped flag silently falling back to
    // a default would be a confusing way to lose an hour-long run.
    bool parseArgs(int argc, char **argv, Options &opt)
    {
        for (int i = 1; i < argc; ++i)
        {
            const char *a = argv[i];
            const bool isFlag = std::strncmp(a, "--", 2) == 0;

            if (!isFlag)
            {
                if (opt.targetPath)
                {
                    std::fprintf(stderr, "unexpected argument '%s'\n", a);
                    return false;
                }
                opt.targetPath = a;
                continue;
            }

            if (std::strcmp(a, "--reference") == 0)
            {
                opt.reference = true;
                continue;
            }

            if (std::strcmp(a, "--view") == 0)
            {
                opt.view = true;
                continue;
            }

            if (std::strcmp(a, "--alpha-blend") == 0)
            {
                opt.alphaBlend = true;
                continue;
            }

            if (std::strcmp(a, "--no-refit") == 0)
            {
                opt.noRefit = true;
                continue;
            }

            if (std::strcmp(a, "--adapt") == 0)
            {
                opt.cfg.adaptSigma = true;
                continue;
            }

            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "%s needs a value\n", a);
                return false;
            }
            const char *v = argv[++i];

            if (std::strcmp(a, "--lines") == 0)
                opt.cfg.lines = std::atoi(v);
            else if (std::strcmp(a, "--iters") == 0)
                opt.iters = std::atol(v);
            else if (std::strcmp(a, "--ink") == 0)
                opt.cfg.ink = (float)std::atof(v);
            else if (std::strcmp(a, "--seed") == 0)
                opt.cfg.seed = (uint64_t)std::strtoull(v, nullptr, 10);
            else if (std::strcmp(a, "--out") == 0)
                opt.out = v;
            else if (std::strcmp(a, "--gpu") == 0)
                opt.gpu = std::atoi(v);
            else if (std::strcmp(a, "--sigma") == 0)
                opt.cfg.sigma = (float)std::atof(v);
            else if (std::strcmp(a, "--stroke") == 0)
                opt.cfg.strokeLen = (float)std::atof(v);
            else if (std::strcmp(a, "--hunger") == 0)
                opt.cfg.hungerSamples = std::atoi(v);
            else if (std::strcmp(a, "--white") == 0)
                opt.cfg.white = (float)std::atof(v);
            else if (std::strcmp(a, "--speed") == 0)
                opt.speed = std::atol(v);
            else if (std::strcmp(a, "--msaa") == 0)
                opt.msaa = std::atoi(v);
            else if (std::strcmp(a, "--motion") == 0)
                opt.motionTau = (float)std::atof(v);
            else if (std::strcmp(a, "--paper") == 0)
                opt.paperTint = (float)std::atof(v);
            else
            {
                std::fprintf(stderr, "unknown option '%s'\n", a);
                return false;
            }
        }

        if (!opt.targetPath)
        {
            std::fprintf(stderr, "no target image given\n");
            return false;
        }
        // ink and sigma take 0 as "derive it from the target", so only a negative
        // value is wrong.
        if (opt.cfg.lines < 1 || opt.iters < 0 || opt.cfg.ink < 0.0f || opt.cfg.sigma < 0.0f)
        {
            std::fprintf(stderr, "--lines must be positive, --iters, --ink and --sigma "
                                 "non-negative\n");
            return false;
        }
        return true;
    }
}

int main(int argc, char **argv)
{
    Options opt;
    if (!parseArgs(argc, argv, opt))
    {
        usage();
        return 1;
    }

    Image target;
    if (!loadImage(opt.targetPath, target))
    {
        std::fprintf(stderr, "failed to load '%s'\n", opt.targetPath);
        return 1;
    }

#ifndef LINEAR_HAVE_VIEWER
    if (opt.view)
    {
        std::fprintf(stderr, "built without the viewer -- reconfigure with "
                             "-DLINEAR_BUILD_VIEWER=ON\n");
        return 1;
    }
#endif

    std::printf("%s %dx%d | %d lines | seed %llu | %s evaluator\n", opt.targetPath, target.w,
                target.h, opt.cfg.lines, (unsigned long long)opt.cfg.seed,
                opt.reference ? "reference" : "incremental");

    // Both paths converge on these, so the result is saved by one piece of code
    // regardless of how it was produced.
    Image result;
    std::vector<Line> finalLines;
    double startRmse = 0.0;
    double finalRmse = 0.0;

#ifdef LINEAR_HAVE_VIEWER
    if (opt.view)
    {
        if (opt.reference)
            std::fprintf(stderr, "note: --reference is ignored under --view; the viewer "
                                 "always uses the incremental evaluator\n");

        ViewerOptions vo;
        vo.iters = opt.iters;
        vo.outPrefix = opt.out;
        vo.gpuIndex = opt.gpu;
        vo.startAlphaBlend = opt.alphaBlend;
        vo.noRefit = opt.noRefit;
        vo.speed = opt.speed < 0 ? 0 : opt.speed;
        vo.msaa = opt.msaa;
        vo.motionTau = opt.motionTau < 0.0f ? 0.0f : opt.motionTau;
        vo.paperTint = opt.paperTint < 0.0f ? 0.0f : (opt.paperTint > 1.0f ? 1.0f : opt.paperTint);

        Runner::FinalState final;
        const int rc = runViewer(target, opt.cfg, vo, final);
        if (rc != 0)
            return rc;

        result = std::move(final.image);
        finalLines = std::move(final.lines);
        startRmse = final.startRmse;
        finalRmse = final.rmse;
    }
    else
#endif
    {
        Optimizer opt_(target, opt.cfg);
        startRmse = opt_.rmse();

        // Printed from the optimiser, not from the config: both may have been left at
        // 0 for it to derive, and a run is not reproducible from a log that does not
        // say what they came out as.
        std::printf("ink %.3f%s | sigma %.2f%s | start RMSE %.5f\n", (double)opt_.inkPerStroke(),
                    opt.cfg.ink > 0.0f ? "" : " (derived)", (double)opt_.sigma(),
                    opt.cfg.sigma > 0.0f ? "" : " (derived)", startRmse);

        if (opt_.balancedLineCount() > 0)
            std::printf("note: %d segments cannot supply this target's darkness; it "
                        "balances at about %d (--lines)\n",
                        opt.cfg.lines, opt_.balancedLineCount());

        using clock = std::chrono::steady_clock;
        const auto begin = clock::now();

        // The naive evaluator runs about four orders of magnitude slower, so it needs a
        // far shorter reporting interval to show any progress at all.
        const long report = opt.reference ? 200 : 50000;
        long accepted = 0;

        const std::string progressPath = opt.out + "_progress.png";

        for (long i = 1; i <= opt.iters; ++i)
        {
            if (opt.reference ? opt_.stepReference() : opt_.step())
                ++accepted;

            // Thousands of add/subtract cycles accrete float rounding into the
            // running total. Rebuilding it from scratch periodically is cheap next to
            // the trials in between, and is the only thing keeping error() honest
            // over a long run. The reference path recomputes every trial anyway.
            if (!opt.reference && i % Optimizer::kResyncInterval == 0)
                opt_.resync();

            if (i % report == 0 || i == opt.iters)
            {
                const double secs = std::chrono::duration<double>(clock::now() - begin).count();
                const double r = opt_.rmse();
                std::printf("  %9ld  RMSE %.5f  (%5.1f%% of start)  accept %4.1f%%  "
                            "sigma %6.2f  %8.0f trials/s\n",
                            i, r, 100.0 * r / (startRmse > 0.0 ? startRmse : 1.0),
                            100.0 * (double)accepted / (double)i, (double)opt_.sigma(),
                            secs > 0.0 ? (double)i / secs : 0.0);
                std::fflush(stdout);

                // Overwritten each time, so a long run can be watched from a file
                // manager or an image viewer that reloads.
                savePNG(progressPath.c_str(), opt_.render());
            }
        }

        result = opt_.render();
        finalLines = opt_.lines();
        finalRmse = opt_.rmse();
    }

    const std::string path = opt.out + ".png";
    if (!savePNG(path.c_str(), result))
    {
        std::fprintf(stderr, "failed to write '%s'\n", path.c_str());
        return 1;
    }

    const std::string linesPath = opt.out + "_lines.txt";
    if (!saveLines(linesPath.c_str(), finalLines, target.w, target.h))
    {
        std::fprintf(stderr, "failed to write '%s'\n", linesPath.c_str());
        return 1;
    }

    std::printf("wrote %s and %s | final RMSE %.5f (%.1f%% of start)\n", path.c_str(),
                linesPath.c_str(), finalRmse,
                100.0 * finalRmse / (startRmse > 0.0 ? startRmse : 1.0));
    return 0;
}
