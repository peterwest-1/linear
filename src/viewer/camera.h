#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

// Orbit camera over the normalised line cloud.
//
// The projection is ORTHOGRAPHIC and must stay that way. The optimiser's whole
// premise is that z carries no fitness signal, which is true precisely because the
// render is orthographic (see the comment in line.h). Under perspective the front
// view would no longer reproduce the target, which would destroy the one thing the
// viewer exists to show. Rotation gives more than enough depth cue on its own.
//
// Header-only and free of Vulkan types, so the projection chain can be unit-tested.
struct OrbitCamera
{
    float yaw = 0.0f;   // radians, about the model +Y axis
    float pitch = 0.0f; // radians
    float zoom = 1.0f;  // multiplies the ortho half-extents; >1 zooms out
    glm::vec2 pan{0.0f, 0.0f};

    // Model-space half-extents of the image rectangle, from NormalizeTransform.
    float halfW = 1.0f;
    float halfH = 1.0f;

    // The cloud spans about +/-1 in every axis, so this comfortably contains it at
    // any orientation. Under orthographic projection the eye distance affects only
    // clipping, never apparent size -- which is why zoom scales the extents rather
    // than moving the eye. Getting that wrong is a classic and confusing bug.
    static constexpr float kFar = 8.0f;

    glm::mat4 view() const
    {
        glm::mat4 m(1.0f);
        m = glm::rotate(m, pitch, glm::vec3(1.0f, 0.0f, 0.0f));
        m = glm::rotate(m, yaw, glm::vec3(0.0f, 1.0f, 0.0f));
        return m;
    }

    // Letterbox: fit the image rectangle inside the window with its aspect intact,
    // so resizing never stretches the picture.
    void extents(float framebufferAspect, float &ax, float &ay) const
    {
        const float imageAspect = halfH > 0.0f ? halfW / halfH : 1.0f;
        ax = halfW * zoom;
        ay = halfH * zoom;
        if (framebufferAspect >= imageAspect)
            ax = ay * framebufferAspect;
        else
            ay = ax / framebufferAspect;
    }

    float halfExtentY(float framebufferAspect) const
    {
        float ax = 0.0f, ay = 0.0f;
        extents(framebufferAspect, ax, ay);
        return ay;
    }

    // How many screen pixels one image pixel currently covers.
    //
    // This matters more than it looks. The CPU rasteriser deposits `ink` into a track
    // one IMAGE pixel wide, while the GPU draws lines one SCREEN pixel wide. Magnify
    // a 256px image into an 800px window and each stroke covers about a third as much
    // of the picture, so the result comes out roughly three times too light. Scaling
    // ink by this factor restores the tone the CPU renderer produces, at any zoom.
    //
    // `normScale` is NormalizeTransform::scale -- model units per image pixel.
    float magnification(float framebufferAspect, int framebufferHeight, float normScale) const
    {
        const float ay = halfExtentY(framebufferAspect);
        if (ay <= 0.0f || framebufferHeight <= 0)
            return 1.0f;
        return normScale * (float)framebufferHeight / (2.0f * ay);
    }

    glm::mat4 proj(float framebufferAspect) const
    {
        float ax = 0.0f, ay = 0.0f;
        extents(framebufferAspect, ax, ay);

        glm::mat4 p = glm::ortho(-ax + pan.x, ax + pan.x,
                                 -ay + pan.y, ay + pan.y,
                                 -kFar, kFar);
        // Vulkan clip space has +Y pointing down, GL has it up, and glm targets GL.
        // Combined with the y negation in NormalizeTransform this lands image row 0
        // at the top of the window -- two flips, and getting either one wrong gives a
        // silently upside-down picture that still looks plausible.
        p[1][1] *= -1.0f;
        return p;
    }

    glm::mat4 viewProj(float framebufferAspect) const { return proj(framebufferAspect) * view(); }

    void orbit(float dxPixels, float dyPixels)
    {
        constexpr float kRadiansPerPixel = 0.008f;
        yaw += dxPixels * kRadiansPerPixel;
        pitch += dyPixels * kRadiansPerPixel;

        // Stopping just short of the poles avoids the gimbal flip at exactly +/-90,
        // where the horizon inverts and dragging suddenly reverses direction.
        constexpr float kLimit = 1.55334f; // 89 degrees
        pitch = std::clamp(pitch, -kLimit, kLimit);
    }

    void zoomBy(float scrollTicks)
    {
        zoom *= std::exp(-0.12f * scrollTicks);
        zoom = std::clamp(zoom, 0.05f, 8.0f);
    }

    void panBy(float dxPixels, float dyPixels, int framebufferHeight)
    {
        if (framebufferHeight <= 0)
            return;
        // Scale by the on-screen extent so a drag tracks the cursor at any zoom.
        const float perPixel = 2.0f * halfH * zoom / (float)framebufferHeight;
        pan.x -= dxPixels * perPixel;
        pan.y += dyPixels * perPixel;
    }

    // Exact, not a lerp toward roughly-front. The reveal is that ONE viewpoint
    // resolves the cloud into the picture, so returning to it has to be precise.
    void snapFront()
    {
        yaw = 0.0f;
        pitch = 0.0f;
        zoom = 1.0f;
        pan = glm::vec2(0.0f, 0.0f);
    }

    bool isFrontView() const
    {
        return yaw == 0.0f && pitch == 0.0f && zoom == 1.0f && pan.x == 0.0f && pan.y == 0.0f;
    }
};
