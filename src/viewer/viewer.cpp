#include "viewer.h"

#include <chrono>
#include <cstdio>

#include "camera.h"
#include "density_target.h"
#include "image_io.h"
#include "line_renderer.h"
#include "lines_export.h"
#include "motion_smoother.h"
#include "palette.h"
#include "runner.h"
#include "transform.h"
#include "ui_panel.h"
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
        UiPanel *ui = nullptr;
        UiPanel::Settings *settings = nullptr;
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

    bool uiHasMouse(const WindowState *s) { return s->ui && s->ui->wantsMouse(); }

    // Hands the camera's orientation to the optimiser, which re-aims the fit at it: the
    // segments then rearrange until the picture resolves from where you are standing
    // rather than from the front.
    //
    // Sent when a drag ENDS rather than every frame it moves. A refit re-renders the
    // whole ink buffer and rebaselines the error, and doing that sixty times a second
    // through a drag would spend the run's trials on angles nobody stopped at.
    void commitFitAngle(WindowState *s)
    {
        if (!s->runner || !s->camera || !s->settings || !s->settings->refitOnOrbit)
            return;
        s->runner->setView(s->camera->yaw, s->camera->pitch);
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

        // A press over the panel belongs to the panel. A RELEASE is always honoured,
        // whoever it lands on -- letting go of an orbit drag on top of the panel would
        // otherwise leave the camera stuck following the mouse forever.
        if (down && uiHasMouse(s))
            return;

        if (button == GLFW_MOUSE_BUTTON_LEFT)
        {
            const bool wasOrbiting = s->orbiting;
            s->orbiting = down;
            if (wasOrbiting && !down)
                commitFitAngle(s);
        }
        else if (button == GLFW_MOUSE_BUTTON_RIGHT || button == GLFW_MOUSE_BUTTON_MIDDLE)
        {
            // Pan and zoom are framing, not orientation -- they move where the picture
            // sits in the window, not the direction it is seen from, so neither one
            // needs a refit.
            s->panning = down;
        }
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
        if (s && s->camera && !uiHasMouse(s))
            s->camera->zoomBy((float)yoffset);
    }

    void onKey(GLFWwindow *w, int key, int, int action, int)
    {
        if (action != GLFW_PRESS)
            return;
        WindowState *s = stateOf(w);
        if (!s)
            return;
        if (s->ui && s->ui->wantsKeyboard())
            return; // the panel has a widget focused; the keystroke is its business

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
            {
                s->camera->snapFront();
                // Aims the fit back at the front too, so F is a way back to the
                // original picture and not just a way to look at the current one
                // head-on. Costs nothing when the fit is already there.
                commitFitAngle(s);
            }
            break;

        case GLFW_KEY_R:
            // Back to the opening scatter. The camera is left exactly where it is --
            // this resets the drawing, not the view of it, and snapping the eye back
            // to the front would hide the very thing being restarted.
            if (s->runner)
                s->runner->reset();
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
    vkOpt.msaa = opt.msaa;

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
    // Asked of the float format separately: it is allowed to support fewer sample
    // counts than the swapchain's colour format, and the two passes are independent.
    const VkSampleCountFlagBits densitySamples =
        DensityTarget::pickSamples(ctx.physicalDevice(), densityFormat, ctx.sampleCount());
    bool densityAvailable = false;
    if (densityFormat != VK_FORMAT_UNDEFINED)
        densityAvailable = density.init(ctx, densityFormat, densitySamples);
    if (!densityAvailable)
        std::fprintf(stderr, "note: no blendable float format -- using 8-bit alpha "
                             "blending, which measures within a grey level of it anyway\n");

    LineRenderer renderer;
    if (!renderer.init(ctx, cfg.lines, densityAvailable ? density.renderPass() : VK_NULL_HANDLE,
                       densitySamples))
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
    // Before start(), so the first trial is already paced rather than a burst of them
    // going through at full speed while the request is still in the channel.
    runner.setSpeed(opt.speed);
    runner.start();

    UiPanel ui;
    UiPanel::Settings settings;
    settings.refitOnOrbit = !opt.noRefit;
    settings.motionTau = opt.motionTau;
    settings.paperTint = opt.paperTint;

    MotionSmoother smoother;
    // A quarter of the long side. Comfortably above the sigma-scale steps an ordinary
    // nudge produces and comfortably below the half-canvas a teleport averages, so the
    // two sort themselves without the threshold needing to be tuned per image.
    smoother.setSnapDistance(0.25f * (float)(target.w > target.h ? target.w : target.h));

    WindowState state;
    state.ctx = &ctx;
    state.runner = &runner;
    state.camera = &camera;
    state.opt = &opt;
    state.ui = &ui;
    state.settings = &settings;
    state.densityMode = &densityMode;
    state.densityAvailable = densityAvailable && renderer.hasDensityPipeline();
    glfwSetWindowUserPointer(ctx.window(), &state);
    glfwSetFramebufferSizeCallback(ctx.window(), onFramebufferSize);
    glfwSetKeyCallback(ctx.window(), onKey);
    glfwSetMouseButtonCallback(ctx.window(), onMouseButton);
    glfwSetCursorPosCallback(ctx.window(), onCursorPos);
    glfwSetScrollCallback(ctx.window(), onScroll);

    // After the camera handlers, never before: the ImGui backend chains to whatever it
    // finds installed, so this order is what lets both see each event.
    if (!ui.init(ctx))
        std::fprintf(stderr, "note: no control panel -- the keys below still work\n");

    std::printf("  drag orbit | scroll zoom | F front | B blend mode | space pause | S save | esc quit\n");
    std::printf("  letting go of an orbit drag re-aims the fit at that angle "
                "(toggle in the panel)\n");

    using clock = std::chrono::steady_clock;
    auto lastTitle = clock::now();
    int framesSinceTitle = 0;
    float fps = 0.0f;

    std::vector<Line> lines;
    RunStats stats;
    auto lastFrame = clock::now();

    while (!ctx.shouldClose())
    {
        glfwPollEvents();

        // Taken at the top, before any of the early-outs below, so a skipped frame
        // still hands its elapsed time to the smoother rather than banking it into one
        // oversized step on the next frame that does draw.
        const auto frameNow = clock::now();
        const float dt = std::chrono::duration<float>(frameNow - lastFrame).count();
        lastFrame = frameNow;

        // Keeps the last snapshot when nothing new has been published, so the frame
        // still draws rather than flickering to nothing.
        runner.snapshot(lines, stats);

        // Where the segments are DRAWN, which past this point is no longer the same
        // question as where they are fitted. Advanced every frame, published or not:
        // between publishes the target holds still and the lag keeps closing on it,
        // which is what carries the motion at frame rates above the publish rate.
        //
        // `lines` stays the fitted truth and is what the save path and the stats
        // readout continue to use -- nothing downstream of here is fed the eased copy
        // except the renderer.
        smoother.setTau(settings.motionTau);
        const std::vector<Line> &display = smoother.advance(lines, dt);

        VkCommandBuffer cmd = ctx.beginFrame();
        if (cmd == VK_NULL_HANDLE)
            continue; // swapchain being rebuilt, or minimised

        // The density attachment matches the window size, so it follows the swapchain
        // whenever that is rebuilt. Safe here: the rebuild waited for device idle.
        if (ctx.consumeSwapchainRecreated() && densityAvailable)
            density.resize(ctx);

        // Built here rather than at the top of the loop so a skipped frame -- a
        // rebuild, a minimised window -- does not leave a set of draw data behind that
        // nothing ever records.
        ui.build(runner, stats, settings, fps, densityMode);

        const glm::mat4 viewProj = camera.viewProj(ctx.aspect());

        // From the optimiser's live value, not from the config. Two reasons, and the
        // first one is fatal: cfg.ink is 0 whenever the run is letting the ink be
        // derived, which is the default, and drawing at ink 0 is drawing nothing at
        // all. The second is the older complaint -- the ink slider moved the fit but
        // not the brightness on screen, because the picture was still being drawn at
        // whatever the run started with.
        //
        // cfg.ink is the fallback for the first frame or two, before the worker has
        // published a snapshot.
        const float inkPerStroke = stats.ink > 0.0f ? stats.ink : cfg.ink;

        // Compensates for the image being magnified into the window -- without this
        // the picture comes out several times too light. See OrbitCamera::magnification.
        const float ink =
            inkPerStroke * camera.magnification(ctx.aspect(), (int)ctx.extent().height, norm.scale);

        const float tint = settings.paperTint;

        if (densityMode)
        {
            // Pass 1: accumulate optical density into the float attachment.
            density.beginPass(cmd, ctx.extent());
            renderer.draw(cmd, ctx.frameIndex(), display, norm, viewProj, ink, tint,
                          LineRenderer::Mode::Density);
            density.endPass(cmd);

            // Pass 2: resolve it with exp(-density), which is shade() verbatim, and
            // only then map the result onto the palette. The clear colour underneath
            // never shows, since the tonemap triangle covers every pixel.
            ctx.beginSwapchainPass(cmd);
            density.drawTonemap(cmd, tint);
            ui.render(cmd);
            ctx.endSwapchainPass(cmd);
        }
        else
        {
            // Here the paper IS the clear colour, so it has to be tinted to match what
            // the tonemap would have produced for bare paper.
            ctx.beginSwapchainPass(cmd, palette::paperAt(0, tint), palette::paperAt(1, tint),
                                   palette::paperAt(2, tint));
            renderer.draw(cmd, ctx.frameIndex(), display, norm, viewProj, ink, tint,
                          LineRenderer::Mode::AlphaBlend);
            ui.render(cmd);
            ctx.endSwapchainPass(cmd);
        }

        ctx.endFrame();

        ++framesSinceTitle;
        const auto now = clock::now();
        const double since = std::chrono::duration<double>(now - lastTitle).count();
        if (since >= 0.25)
        {
            fps = (float)((double)framesSinceTitle / since);

            // The angle the PICTURE resolves at, which since the fit follows the
            // camera is no longer the same question as where the camera is standing.
            char fit[48];
            if (stats.yaw == 0.0f && stats.pitch == 0.0f)
                std::snprintf(fit, sizeof(fit), "fit front");
            else
                std::snprintf(fit, sizeof(fit), "fit %+.0f/%+.0f deg",
                              (double)stats.yaw * 57.2957795, (double)stats.pitch * 57.2957795);

            char title[400];
            std::snprintf(title, sizeof(title),
                          "linear -- %ld iters | RMSE %.5f (%.0f%% of start) | accept %.1f%% | "
                          "sigma %.2f | %d/%d segments | %.0f fps | %s | %s%s",
                          stats.iters, stats.rmse,
                          100.0 * stats.rmse / (stats.startRmse > 0.0 ? stats.startRmse : 1.0),
                          stats.iters > 0 ? 100.0 * (double)stats.accepted / (double)stats.iters : 0.0,
                          (double)stats.sigma, stats.activeLines, stats.totalLines,
                          (double)fps, fit,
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
    ui.shutdown(ctx.device());
    renderer.shutdown(ctx.device());
    density.shutdown(ctx.device());
    ctx.shutdown();
    return 0;
}
