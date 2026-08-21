#include "ui_panel.h"

#include <cstdio>

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_vulkan.h"

namespace
{
    // ImGui's Vulkan backend allocates one combined image sampler per texture it is
    // given, and this panel has exactly one: the font atlas. A handful of spare sets
    // costs nothing and leaves room for a texture being added later.
    constexpr uint32_t kDescriptorCount = 8;

    // Top of the speed slider. Past a certain rate pacing stops meaning anything --
    // the optimiser cannot hit a million trials a second on any target worth watching
    // -- so the last stop is given over to "unlimited", which the Runner spells as 0.
    constexpr float kSpeedMax = 1000000.0f;
    constexpr float kSpeedMin = 100.0f;

    // Top of the motion slider. Linear rather than logarithmic because the range is
    // barely one decade wide and because 0 has to be a reachable stop -- it is the
    // "draw the fit exactly as it is" setting, and a log slider cannot include it.
    constexpr float kMotionTauMax = 0.60f;

    long speedToRunner(float slider)
    {
        return slider >= kSpeedMax ? 0 : (long)slider;
    }

    float speedFromRunner(long speed)
    {
        return speed <= 0 ? kSpeedMax : (float)speed;
    }

    void checkVk(VkResult r)
    {
        if (r != VK_SUCCESS)
            std::fprintf(stderr, "imgui: vulkan call failed (%d)\n", (int)r);
    }
}

bool UiPanel::init(VkContext &ctx)
{
    VkDescriptorPoolSize size{};
    size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    size.descriptorCount = kDescriptorCount;

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    // The backend frees individual sets when a texture goes away, which is only legal
    // out of a pool created with this flag.
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.maxSets = kDescriptorCount;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &size;

    if (vkCreateDescriptorPool(ctx.device(), &poolInfo, nullptr, &pool_) != VK_SUCCESS)
    {
        std::fprintf(stderr, "imgui: could not create a descriptor pool\n");
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO &io = ImGui::GetIO();
    // No imgui.ini: the panel has one fixed position and nothing worth persisting, and
    // writing a file into whatever directory the binary was run from would be rude.
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();

    // install_callbacks = true, and this runs AFTER the viewer has installed its own.
    // The backend chains to whatever was there before, so both get the event: ImGui
    // updates its input state, then the camera handlers run and check wantsMouse().
    // Initialising in the other order would silently lose every camera drag.
    if (!ImGui_ImplGlfw_InitForVulkan(ctx.window(), true))
    {
        std::fprintf(stderr, "imgui: GLFW backend failed\n");
        ImGui::DestroyContext();
        vkDestroyDescriptorPool(ctx.device(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        return false;
    }
    glfwReady_ = true;

    ImGui_ImplVulkan_InitInfo info{};
    info.Instance = ctx.instance();
    info.PhysicalDevice = ctx.physicalDevice();
    info.Device = ctx.device();
    info.QueueFamily = ctx.graphicsFamily();
    info.Queue = ctx.graphicsQueue();
    info.DescriptorPool = pool_;
    // The swapchain pass, which is where the panel is recorded. Only compatibility
    // matters here, not identity -- a swapchain rebuild makes a new framebuffer but
    // the pass keeps its one attachment in the same format, so the pipeline built
    // against this handle stays valid across a resize.
    info.RenderPass = ctx.renderPass();
    info.Subpass = 0;
    info.MinImageCount = 2;
    info.ImageCount = ctx.imageCount() < 2 ? 2 : ctx.imageCount();
    // Has to agree with the swapchain pass it is recorded into, like every other
    // pipeline here. The panel gets antialiased text out of it for free.
    info.MSAASamples = ctx.sampleCount();
    info.CheckVkResultFn = checkVk;

    if (!ImGui_ImplVulkan_Init(&info))
    {
        std::fprintf(stderr, "imgui: Vulkan backend failed\n");
        ImGui_ImplGlfw_Shutdown();
        glfwReady_ = false;
        ImGui::DestroyContext();
        vkDestroyDescriptorPool(ctx.device(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
        return false;
    }
    vulkanReady_ = true;

    // The font atlas uploads itself on the first frame that needs it, so there is no
    // one-off command buffer to submit here.
    ready_ = true;
    return true;
}

void UiPanel::shutdown(VkDevice device)
{
    if (vulkanReady_)
    {
        ImGui_ImplVulkan_Shutdown();
        vulkanReady_ = false;
    }
    if (glfwReady_)
    {
        ImGui_ImplGlfw_Shutdown();
        glfwReady_ = false;
    }
    if (ready_ || pool_ != VK_NULL_HANDLE)
        ImGui::DestroyContext();
    if (pool_ != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(device, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
    ready_ = false;
}

bool UiPanel::wantsMouse() const
{
    return ready_ && ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantCaptureMouse;
}

bool UiPanel::wantsKeyboard() const
{
    return ready_ && ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantCaptureKeyboard;
}

void UiPanel::build(Runner &runner, const RunStats &stats, Settings &settings, float fps,
                    bool densityMode)
{
    if (!ready_)
        return;

    if (!seeded_)
    {
        ink_ = stats.ink > 0.0f ? stats.ink : ink_;
        sigma_ = stats.sigma > 0.0f ? stats.sigma : sigma_;
        speed_ = speedFromRunner(stats.speed);
        seeded_ = true;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    // Averaged over half a second rather than taken per frame: the worker publishes on
    // its own schedule, so a per-frame difference is mostly sampling noise.
    rateWindow_ += ImGui::GetIO().DeltaTime;
    if (rateWindow_ >= 0.5f)
    {
        // A reset takes the iteration counter back to zero, so the difference across
        // the window that straddles it is negative. Report nothing rather than a
        // nonsense rate; the next window measures the restarted run properly.
        const long done = stats.iters - rateIters_;
        measuredRate_ = done > 0 ? (float)done / rateWindow_ : 0.0f;
        rateIters_ = stats.iters;
        rateWindow_ = 0.0f;
    }

    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("linear");

    // --- what the run is doing ------------------------------------------------
    ImGui::Text("%ld iters   %.0f trials/s   %.0f fps", stats.iters, (double)measuredRate_,
                (double)fps);
    ImGui::Text("RMSE %.5f  (%.1f%% of start)", stats.rmse,
                100.0 * stats.rmse / (stats.startRmse > 0.0 ? stats.startRmse : 1.0));
    ImGui::Text("accept %.1f%%   %d/%d segments",
                stats.iters > 0 ? 100.0 * (double)stats.accepted / (double)stats.iters : 0.0,
                stats.activeLines, stats.totalLines);
    ImGui::TextUnformatted(stats.finished  ? "finished"
                           : runner.paused() ? "paused"
                                             : "running");

    // Same request the R key posts. Not confirmed and not undoable, which is the right
    // trade for a knob whose whole job is "start that again": the run it discards is
    // reproducible, since a reset rewinds the RNG as well as the picture.
    ImGui::SameLine();
    if (ImGui::Button("reset"))
        runner.reset();
    ImGui::SetItemTooltip("Scatter the segments back to the cloud the run opened on, "
                          "with the trial budget refilled (R).\n"
                          "Keeps ink, sigma, speed and the fit angle, so it is the way "
                          "to watch the same run again under a different setting.");

    ImGui::Separator();

    // --- the two live values --------------------------------------------------
    //
    // Both are posted to the Runner rather than applied here: the Optimizer lives on
    // the worker thread. Ink costs a full re-render to change, which is why it is only
    // sent when the slider actually moved.
    // Up to 2.0, and logarithmic with it: the derived default is around 0.3 on a
    // photograph but near 1.4 on a line drawing, and a slider that cannot reach the
    // value the run started at would drag the picture somewhere else the moment it was
    // touched.
    if (ImGui::SliderFloat("ink", &ink_, 0.01f, 2.0f, "%.3f", ImGuiSliderFlags_Logarithmic))
        runner.setInk(ink_);
    ImGui::SetItemTooltip("Optical density per stroke. Darker strokes, fewer needed.");

    if (ImGui::SliderFloat("sigma", &sigma_, 0.3f, 64.0f, "%.2f", ImGuiSliderFlags_Logarithmic))
        runner.setSigma(sigma_);
    ImGui::SetItemTooltip("Mutation step size in pixels. Large explores, small refines.");

    // Logarithmic because the useful range spans four decades: a few hundred trials a
    // second to watch individual segments move, tens of thousands to converge in a
    // reasonable time.
    if (ImGui::SliderFloat("speed", &speed_, kSpeedMin, kSpeedMax,
                           speed_ >= kSpeedMax ? "unlimited" : "%.0f trials/s",
                           ImGuiSliderFlags_Logarithmic))
        runner.setSpeed(speedToRunner(speed_));
    ImGui::SetItemTooltip("How fast the optimiser is allowed to run. Slow it down to "
                          "watch the cloud migrate after a refit.");

    // Adopt whatever the run actually holds while the slider is idle. With --adapt the
    // optimiser moves sigma itself, and a slider frozen at the last value the user set
    // would be quietly lying about the state of the run.
    if (!ImGui::IsAnyItemActive())
    {
        if (stats.sigma > 0.0f)
            sigma_ = stats.sigma;
        if (stats.ink > 0.0f)
            ink_ = stats.ink;
        speed_ = speedFromRunner(stats.speed);
    }

    ImGui::Separator();

    // --- how it moves ---------------------------------------------------------
    //
    // Written straight into settings rather than posted to the Runner like the three
    // above: this one never leaves the render thread. It changes where the segments are
    // DRAWN, not where they are fitted, so the optimiser has no business knowing about
    // it and there is no data race to keep at arm's length.
    ImGui::SliderFloat("motion", &settings.motionTau, 0.0f, kMotionTauMax,
                       settings.motionTau <= 0.0f ? "off" : "%.2f s");
    ImGui::SetItemTooltip("Seconds of lag between where a segment is fitted and where "
                          "it is drawn. Off draws the fit exactly.\n"
                          "Pair it with a low speed -- with every segment moving at "
                          "once the drift reads as blur.");

    ImGui::SliderFloat("paper", &settings.paperTint, 0.0f, 1.0f,
                       settings.paperTint <= 0.0f ? "greyscale" : "%.2f");
    ImGui::SetItemTooltip("Warm ink on warm paper instead of black on white.\n"
                          "Applied after exp(-density), so it cannot touch the fit -- "
                          "but only at 0 does the window still match result.png.");

    ImGui::Separator();

    // --- where the picture resolves -------------------------------------------
    ImGui::Checkbox("refit to view on orbit", &settings.refitOnOrbit);
    ImGui::SetItemTooltip("Let go of an orbit drag and the cloud rearranges so the "
                          "picture resolves from there instead of the front.");

    const bool front = stats.yaw == 0.0f && stats.pitch == 0.0f;
    if (front)
        ImGui::TextUnformatted("fitting: front view");
    else
        ImGui::Text("fitting: yaw %+.1f deg  pitch %+.1f deg",
                    (double)stats.yaw * 57.2957795, (double)stats.pitch * 57.2957795);

    ImGui::Separator();
    ImGui::TextDisabled("%s blending -- drag orbit, scroll zoom,\nF front, B blend, "
                        "space pause,\nR reset, S save, esc quit",
                        densityMode ? "density" : "alpha");

    ImGui::End();
    ImGui::Render();
}

void UiPanel::render(VkCommandBuffer cmd)
{
    if (!ready_)
        return;
    if (ImDrawData *data = ImGui::GetDrawData())
        ImGui_ImplVulkan_RenderDrawData(data, cmd);
}
