#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "image_io.h"
#include "optimizer.h"

namespace
{
    struct Options
    {
        const char *targetPath = nullptr;
        OptimizerConfig cfg;
        long iters = 1000000;
        std::string out = "result";
        bool reference = false;
    };

    void usage()
    {
        std::fprintf(stderr,
                     "usage: lineart <target-image> [options]\n"
                     "\n"
                     "  --lines N     segment count      (default 4000)\n"
                     "  --iters N     trial count        (default 1000000)\n"
                     "  --ink F       density per stroke (default 0.10)\n"
                     "  --seed N      RNG seed           (default 12345)\n"
                     "  --out PREFIX  output prefix      (default \"result\")\n"
                     "  --reference   use the naive evaluator (for validation)\n");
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
        if (opt.cfg.lines < 1 || opt.iters < 0 || opt.cfg.ink <= 0.0f)
        {
            std::fprintf(stderr, "--lines and --ink must be positive, --iters non-negative\n");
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

    Optimizer opt_(target, opt.cfg);
    const double startRmse = opt_.rmse();

    std::printf("%s %dx%d | %d lines | ink %.3f | seed %llu | %s evaluator\n",
                opt.targetPath, target.w, target.h, opt.cfg.lines, (double)opt.cfg.ink,
                (unsigned long long)opt.cfg.seed, opt.reference ? "reference" : "incremental");
    std::printf("start RMSE %.5f\n", startRmse);

    using clock = std::chrono::steady_clock;
    const auto begin = clock::now();

    // The naive evaluator runs about four orders of magnitude slower, so it needs a
    // far shorter reporting interval to show any progress at all.
    const long report = opt.reference ? 200 : 50000;
    long accepted = 0;

    for (long i = 1; i <= opt.iters; ++i)
    {
        if (opt.reference ? opt_.stepReference() : opt_.step())
            ++accepted;

        if (i % report == 0 || i == opt.iters)
        {
            const double secs = std::chrono::duration<double>(clock::now() - begin).count();
            const double r = opt_.rmse();
            std::printf("  %9ld  RMSE %.5f  (%5.1f%% of start)  accept %4.1f%%  %8.0f trials/s\n",
                        i, r, 100.0 * r / (startRmse > 0.0 ? startRmse : 1.0),
                        100.0 * (double)accepted / (double)i,
                        secs > 0.0 ? (double)i / secs : 0.0);
            std::fflush(stdout);
        }
    }

    const Image result = opt_.render();
    const std::string path = opt.out + ".png";
    if (!savePNG(path.c_str(), result))
    {
        std::fprintf(stderr, "failed to write '%s'\n", path.c_str());
        return 1;
    }

    std::printf("wrote %s | final RMSE %.5f (%.1f%% of start)\n", path.c_str(), opt_.rmse(),
                100.0 * opt_.rmse() / (startRmse > 0.0 ? startRmse : 1.0));
    return 0;
}
