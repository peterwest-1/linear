#include "viewer.h"

#include <chrono>
#include <cstdio>

#include "camera.h"
#include "density_target.h"
#include "image_io.h"
#include "line_renderer.h"
#include "lines_export.h"
#include "runner.h"
#include "transform.h"
#include "vk_context.h"

namespace
{
    // GLFW gives one user pointer per window and several callbacks need it, so they
    // share a single struct rather than fighting over it.
    struct WindowState
    {
        VkContext *ctx = nullptr;
        Runner *runner = nullptr;
        OrbitCamera *camera = nullptr;
        const ViewerOptions *opt = nullptr;
        bool *densityMode = nullptr;
        bool densityAvailable = false;

        bool orbiting = false;
        bool panning = false;
        double lastX = 0.0;
        double lastY = 0.0;
    };

    WindowState *stateOf(GLFWwindow *w)
    {
        return static_cast<WindowState *>(glfwGetWindowUserPointer(w));
    }

    void onFramebufferSize(GLFWwindow *w, int, int)
    {
        if (WindowState *s = stateOf(w))
            s->ctx->markResized();
    }

    void onMouseButton(GLFWwindow *w, int button, int action, int)
    {
        WindowState *s = stateOf(w);
        if (!s)
            return;
        const bool down = action == GLFW_PRESS;
        if (button == GLFW_MOUSE_BUTTON_LEFT)
            s->orbiting = down;
        else if (button == GLFW_MOUSE_BUTTON_RIGHT || button == GLFW_MOUSE_BUTTON_MIDDLE)
            s->panning = down;
        glfwGetCursorPos(w, &s->lastX, &s->lastY);
    }

    void onCursorPos(GLFWwindow *w, double x, double y)
    {
        WindowState *s = stateOf(w);
        if (!s || !s->camera)
            return;

        const double dx = x - s->lastX;
        const double dy = y - s->lastY;
        s->lastX = x;
        s->lastY = y;

        if (s->orbiting)
        {
            s->camera->orbit((float)dx, (float)dy);
        }
        else if (s->panning)
        {
            int fw = 0, fh = 0;
            glfwGetFramebufferSize(w, &fw, &fh);
            s->camera->panBy((float)dx, (float)dy, fh);
        }
    }

    void onScroll(GLFWwindow *w, double, double yoffset)
    {
        WindowState *s = stateOf(w);
        if (s && s->camera)
            s->camera->zoomBy((float)yoffset);
    }

    void onKey(GLFWwindow *w, int key, int, int action, int)
    {
        if (action != GLFW_PRESS)
            return;
        WindowState *s = stateOf(w);
        if (!s)
            return;

        switch (key)
        {
        case GLFW_KEY_ESCAPE:
            glfwSetWindowShouldClose(w, GLFW_TRUE);
            break;

        case GLFW_KEY_SPACE:
            if (s->runner)
                s->runner->setPaused(!s->runner->paused());
            break;

        case GLFW_KEY_F:
        case GLFW_KEY_HOME:
            if (s->camera)
                s->camera->snapFront();
            break;

        case GLFW_KEY_B:
            // Expect the two to look the same -- measured, they differ by about one
            // grey level. That is the point of leaving the toggle in: the density
            // path is justified by being shade() exactly and order-independent by
            // construction, not by looking different, and this keeps that claim
            // checkable instead of asserted.
            if (s->densityMode && s->densityAvailable)
            {
                *s->densityMode = !*s->densityMode;
                std::printf("blend mode: %s\n",
                            *s->densityMode ? "float density + exp(-d)" : "8-bit alpha blend");
            }
            break;

        case GLFW_KEY_S:
            // Snapshot to disk without waiting for the run to end. Takes the
            // optimiser's own render rather than reading back the framebuffer, so
            // what lands on disk is the real result at whatever the current state is.
            if (s->runner && s->opt)
            {
                std::vector<Line> lines;
                RunStats stats;
                s->runner->snapshot(lines, stats);
                if (!lines.empty())
                {
                    const std::string path = s->opt->outPrefix + "_lines.txt";
                    if (saveLines(path.c_str(), lines, s->runner->width(), s->runner->height()))
                        std::printf("wrote %s at %ld iters\n", path.c_str(), stats.iters);
                }
            }
            break;

        default:
            break;
        }
    }
}

int runViewer(const Image &target, const OptimizerConfig &cfg, const ViewerOptions &opt,
              Runner::FinalState &out)
{
    std::printf("vulkan devices:\n");

    VkContextOptions vkOpt;
    vkOpt.title = "linear";
    vkOpt.gpuIndex = opt.gpuIndex;

    VkContext ctx;
    if (!ctx.init(vkOpt))
    {
        std::fprintf(stderr, "viewer: initialisation failed\n");
        return 1;
    }

    // Float density accumulation is preferred but optional: if no float format can be
    // both blended into and sampled, the viewer falls back to the alpha-blend path
    // rather than refusing to start.
    DensityTarget density;
    const VkFormat densityFormat = DensityTarget::pickFormat(ctx.physicalDevice());
    bool densityAvailable = false;
    if (densityFormat != VK_FORMAT_UNDEFINED)
        densityAvailable = density.init(ctx, densityFormat);
    if (!densityAvailable)
        std::fprintf(stderr, "note: no blendable float format -- using 8-bit alpha "
                             "blending, which measures within a grey level of it anyway\n");

    LineRenderer renderer;
    if (!renderer.init(ctx, cfg.lines, densityAvailable ? density.renderPass() : VK_NULL_HANDLE))
    {
        std::fprintf(stderr, "viewer: renderer initialisation failed\n");
        ctx.shutdown();
        return 1;
    }

    bool densityMode = densityAvailable && renderer.hasDensityPipeline() && !opt.startAlphaBlend;

    const NormalizeTransform norm = NormalizeTransform::forImage(target.w, target.h);

    OrbitCamera camera;
    camera.halfW = norm.halfW;
    camera.halfH = norm.halfH;

    Runner runner(target, cfg, opt.iters);
    runner.start();

    WindowState state;
    state.ctx = &ctx;
    state.runner = &runner;
    state.camera = &camera;
    state.opt = &opt;
    state.densityMode = &densityMode;
    state.densityAvailable = densityAvailable && renderer.hasDensityPipeline();
    glfwSetWindowUserPointer(ctx.window(), &state);
    glfwSetFramebufferSizeCallback(ctx.window(), onFramebufferSize);
    glfwSetKeyCallback(ctx.window(), onKey);
    glfwSetMouseButtonCallback(ctx.window(), onMouseButton);
    glfwSetCursorPosCallback(ctx.window(), onCursorPos);
    glfwSetScrollCallback(ctx.window(), onScroll);

    std::printf("  drag orbit | scroll zoom | F front | B blend mode | space pause | S save | esc quit\n");

    using clock = std::chrono::steady_clock;
    auto lastTitle = clock::now();
    int framesSinceTitle = 0;

    std::vector<Line> lines;
    RunStats stats;

    while (!ctx.shouldClose())
    {
        glfwPollEvents();

        // Keeps the last snapshot when nothing new has been published, so the frame
        // still draws rather than flickering to nothing.
        runner.snapshot(lines, stats);

        VkCommandBuffer cmd = ctx.beginFrame();
        if (cmd == VK_NULL_HANDLE)
            continue; // swapchain being rebuilt, or minimised

        // The density attachment matches the window size, so it follows the swapchain
        // whenever that is rebuilt. Safe here: the rebuild waited for device idle.
        if (ctx.consumeSwapchainRecreated() && densityAvailable)
            density.resize(ctx);

        const glm::mat4 viewProj = camera.viewProj(ctx.aspect());

        // Compensates for the image being magnified into the window -- without this
        // the picture comes out several times too light. See OrbitCamera::magnification.
        const float ink =
            cfg.ink * camera.magnification(ctx.aspect(), (int)ctx.extent().height, norm.scale);

        if (densityMode)
        {
            // Pass 1: accumulate optical density into the float attachment.
            density.beginPass(cmd, ctx.extent());
            renderer.draw(cmd, ctx.frameIndex(), lines, norm, viewProj, ink,
                          LineRenderer::Mode::Density);
            density.endPass(cmd);

            // Pass 2: resolve it with exp(-density), which is shade() verbatim.
            ctx.beginSwapchainPass(cmd);
            density.drawTonemap(cmd);
            ctx.endSwapchainPass(cmd);
        }
        else
        {
            ctx.beginSwapchainPass(cmd);
            renderer.draw(cmd, ctx.frameIndex(), lines, norm, viewProj, ink,
                          LineRenderer::Mode::AlphaBlend);
            ctx.endSwapchainPass(cmd);
        }

        ctx.endFrame();

        ++framesSinceTitle;
        const auto now = clock::now();
        const double since = std::chrono::duration<double>(now - lastTitle).count();
        if (since >= 0.25)
        {
            char title[320];
            std::snprintf(title, sizeof(title),
                          "linear -- %ld iters | RMSE %.5f (%.0f%% of start) | accept %.1f%% | "
                          "%.0f fps | %s | %s%s",
                          stats.iters, stats.rmse,
                          100.0 * stats.rmse / (stats.startRmse > 0.0 ? stats.startRmse : 1.0),
                          stats.iters > 0 ? 100.0 * (double)stats.accepted / (double)stats.iters : 0.0,
                          (double)framesSinceTitle / since,
                          camera.isFrontView() ? "front" : "orbited",
                          densityMode ? "density" : "alpha",
                          stats.finished ? " | finished" : (runner.paused() ? " | paused" : ""));
            glfwSetWindowTitle(ctx.window(), title);
            lastTitle = now;
            framesSinceTitle = 0;
        }
    }

    // Stop and join the worker BEFORE tearing down Vulkan: nothing should be
    // mid-publish while the device goes away, and the caller needs a quiescent
    // optimiser to read the result from.
    out = runner.finish();

    vkDeviceWaitIdle(ctx.device());
    renderer.shutdown(ctx.device());
    density.shutdown(ctx.device());
    ctx.shutdown();
    return 0;
}
