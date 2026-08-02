#pragma once

#include "runner.h"
#include "vk_context.h"

// Dear ImGui, wired to the existing GLFW window and swapchain pass.
//
// Deliberately the only file in the project that includes an ImGui header: everything
// else deals in RunStats and Runner's control methods, so the UI toolkit stays a
// detail of the viewer rather than something the optimiser or the renderer know about.
//
// Draws inside VkContext's swapchain pass rather than a pass of its own, so it costs
// no extra attachment, no extra submit and no extra layout transition -- it is simply
// the last thing recorded before the pass ends.
class UiPanel
{
public:
    // The panel is optional in the same way the density path is: if it cannot be set
    // up the viewer says so and carries on without it, rather than refusing to open a
    // window over a UI toolkit.
    bool init(VkContext &ctx);
    void shutdown(VkDevice device);
    bool ready() const { return ready_; }

    // Whether ImGui has claimed the input this frame. The viewer's own camera and key
    // handlers have to ask, or dragging a slider would orbit the cloud behind it.
    bool wantsMouse() const;
    bool wantsKeyboard() const;

    struct Settings
    {
        // Re-aim the fit at the camera whenever an orbit drag finishes. Off gives the
        // original behaviour -- orbit purely to inspect the cloud, with the picture
        // still resolving from the front.
        bool refitOnOrbit = true;

        // Seconds of lag between where a segment is fitted and where it is drawn.
        // 0 is off. Owned by the viewer and applied on the render thread, so unlike
        // ink and sigma it is NOT posted to the Runner -- there is no thread to cross.
        // See MotionSmoother.
        float motionTau = 0.12f;

        // Ink-on-paper palette strength, 0 to 1. 0 is plain greyscale, which is the
        // only setting where the window still matches result.png pixel for pixel.
        // Viewer-side like motionTau, and for the same reason. See palette.h.
        float paperTint = 1.0f;
    };

    // Builds this frame's UI and posts any change straight to the runner. Call between
    // acquiring the frame and recording the swapchain pass.
    void build(Runner &runner, const RunStats &stats, Settings &settings, float fps,
               bool densityMode);

    // Records the built UI. Must be called inside the swapchain pass.
    void render(VkCommandBuffer cmd);

private:
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    bool ready_ = false;
    bool glfwReady_ = false;
    bool vulkanReady_ = false;

    // The user's setpoints, which are not the same thing as the run's current values:
    // with --adapt the optimiser moves sigma on its own, and the slider has to follow
    // it without fighting the hand that is dragging it. Seeded from the first stats
    // the panel sees.
    bool seeded_ = false;
    float ink_ = 0.1f;
    float sigma_ = 16.0f;

    // Trials per second, held as a float so the slider can be logarithmic. The top
    // stop means unlimited, which the Runner spells as 0 -- see kSpeedMax.
    float speed_ = 5000.0f;

    // Measured trial rate, which is not the same thing as the cap above: the cap can
    // sit above what the machine will actually do, and then only this tells you so.
    float rateWindow_ = 0.0f;
    long rateIters_ = 0;
    float measuredRate_ = 0.0f;
};
