/*
 * Simple Camera Display Application - Following Di1Media Documentation Example
 * 
 * This implements the exact pattern from di1media_overview.md:
 * - Camera capture (adapted for ICA1 format)
 * - Primary plane (NV16) + OSD plane (RGB565) + Alpha plane
 * - SceneManager for atomic commits
 * - vgaux for OSD text overlay
 * - FPS display on OSD
 */

#include "cv_mem.h"
#include "cv_image.h"
#include "capture.h"
#include "drm_plane.h"
#include "vgaux.h"
#include <iostream>
#include <chrono>
#include <thread>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>

// ============================================================
// Global flag for graceful shutdown
// ============================================================
std::atomic<bool> g_running{true};

void signal_handler(int signum) {
    (void)signum;
    g_running = false;
    std::cout << "\nShutting down..." << std::endl;
}

// Configure ISP via media-ctl (required for iCatch cameras)
bool configure_isp() {
    std::cout << "[ISP] Configuring ISP via media-ctl..." << std::endl;
    int ret = system("media-ctl -d /dev/media0 --set-v4l2 '\"ISP0\":0[fmt:Y8_1X8/1920x1080]'");
    if (ret != 0) {
        std::cerr << "Warning: media-ctl ISP config failed (ret=" << ret << ")" << std::endl;
        return false;
    }
    std::cout << "[ISP] ISP configured for ICA1 1920x1080" << std::endl;
    return true;
}

int main() {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::cout << "=========================================" << std::endl;
    std::cout << "Di1Media Example Pattern - Camera Display" << std::endl;
    std::cout << "=========================================" << std::endl;

    // -------------------------------------------------------------------------
    // 1. Initialize memory subsystem
    // -------------------------------------------------------------------------
    std::cout << "[1/6] Initializing CMA memory..." << std::endl;
    di1media::video_mem_init();
    std::cout << "      CMA initialized" << std::endl;

    // -------------------------------------------------------------------------
    // 2. Open video capture
    // -------------------------------------------------------------------------
    // Note: Our iCatch camera uses ICA1, not YUYV. We'll capture ICA1 and convert to NV16 for display.
    std::cout << "[2/6] Opening camera..." << std::endl;
    
    const char* camera_device = "/dev/video0";
    uint32_t cam_format = V4L2_PIX_FMT_ICA1;  // iCatch native format
    uint32_t cam_width = 1920;
    uint32_t cam_height = 1088;  // 16-byte aligned
    
    video_capture_config_t cap_config = {
        .timeout_ms = 2000,
        .buffer_count = 4,
        .memory_type = VIDEO_CAPTURE_MEMORY_AUTO,
        .fps = 30,
        .max_retries = 8
    };
    
    video_capture_handle_t cap = video_capture_init_ex(
        camera_device, cam_format, cam_width, cam_height, &cap_config
    );
    
    if (!cap) {
        std::cerr << "ERROR: Failed to open camera!" << std::endl;
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      Camera opened: " << cam_width << "x" << cam_height << " ICA1" << std::endl;

    // -------------------------------------------------------------------------
    // 3. Allocate working buffers (ICA1 format - matches camera & display)
    // -------------------------------------------------------------------------
    std::cout << "[3/6] Allocating buffers..." << std::endl;
    
    // We'll use ICA1 for everything - camera outputs ICA1, display accepts ICA1
    // No format conversion needed!
    di1media::Image display_frame;
    if (display_frame.alloc(cam_width, cam_height, di1media::VIDEO_FMT_ICA1) != 0) {
        std::cerr << "ERROR: Failed to allocate display frame buffer!" << std::endl;
        video_capture_cleanup(cap);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      ICA1 display buffer allocated" << std::endl;

    // -------------------------------------------------------------------------
    // 4. Initialize display + OSD (primary NV16 + OSD RGB565 + Alpha)
    // -------------------------------------------------------------------------
    std::cout << "[4/6] Initializing display + OSD..." << std::endl;
    
    int disp_width = 1920;
    int disp_height = 1080;  // Visible height (1088 buffer, 1080 visible)
    
    // Primary plane - ICA1 format (matches camera, zero copy!)
    DrmPlaneSurface primary;
    if (primary.init(DrmPlaneSurface::PRIMARY, disp_width, disp_height, FCC_ICA1) != 0) {
        std::cerr << "ERROR: Failed to create primary plane!" << std::endl;
        display_frame.free();
        video_capture_cleanup(cap);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      Primary plane (ICA1) created" << std::endl;

    // OSD plane - RGB565
    DrmPlaneSurface osd;
    if (osd.init(DrmPlaneSurface::OSD, disp_width, disp_height, FCC_RGB565) != 0) {
        std::cerr << "ERROR: Failed to create OSD plane!" << std::endl;
        primary.release();
        display_frame.free();
        video_capture_cleanup(cap);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      OSD plane (RGB565) created" << std::endl;

    // Alpha plane - for OSD transparency
    DrmPlaneSurface alpha;
    if (alpha.init(DrmPlaneSurface::ALPHA, disp_width, disp_height, FCC_ALPHA) != 0) {
        std::cerr << "ERROR: Failed to create Alpha plane!" << std::endl;
        osd.release();
        primary.release();
        display_frame.free();
        video_capture_cleanup(cap);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      Alpha plane created" << std::endl;

    // SceneManager for atomic commits
    SceneManager scene;
    scene.bind(&primary);
    scene.bind(&osd);
    scene.bind(&alpha);
    std::cout << "      SceneManager bound (primary + OSD + alpha)" << std::endl;

    // vgaux initialization for OSD drawing
    VGAUX_FRAMEBUFFER rgb_fb[2], a8_fb[2];
    for (int i = 0; i < 2; i++) {
        rgb_fb[i].laddr = (uint64_t)osd.get_vaddr(i);
        rgb_fb[i].paddr = (uint64_t)osd.get_paddr(i);
        a8_fb[i].laddr = (uint64_t)alpha.get_vaddr(i);
        a8_fb[i].paddr = (uint64_t)alpha.get_paddr(i);
    }
    
    if (vgaux_initialize(disp_width, disp_height, 2, rgb_fb, a8_fb) != 0) {
        std::cerr << "ERROR: Failed to initialize vgaux!" << std::endl;
        alpha.release();
        osd.release();
        primary.release();
        display_frame.free();
        video_capture_cleanup(cap);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      vgaux (OSD) initialized" << std::endl;

    // -------------------------------------------------------------------------
    // 5. Main loop
    // -------------------------------------------------------------------------
    std::cout << "[5/6] Starting capture loop (Press Ctrl+C to exit)..." << std::endl;
    std::cout << "-----------------------------------------" << std::endl;

    // Start camera streaming
    video_capture_start(cap);

    video_frame_t frame;
    auto last_fps_time = std::chrono::steady_clock::now();
    int frame_count = 0;
    float current_fps = 0.0f;

    while (g_running) {
        // ---------------------------------------------------------
        // Capture
        // ---------------------------------------------------------
        int ret = video_capture_get_frame(cap, &frame);
        if (ret != 0) {
            std::cerr << "Warning: Capture failed (ret=" << ret << ")" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // ---------------------------------------------------------
        // Convert: ICA1 (camera) -> ICA1 (display) = NO CONVERSION NEEDED!
        // ---------------------------------------------------------
        // Wrap captured frame as non-owning Image view
        di1media::Image capture_img(
            frame.width, frame.height,
            frame.paddr, static_cast<uint8_t*>(frame.vaddr),
            di1media::VIDEO_FMT_ICA1, frame.size
        );

        // Hardware copy: camera buffer -> display buffer (both ICA1)
        if (di1media::image_copy(&display_frame, &capture_img) != 0) {
            std::cerr << "Warning: Copy failed" << std::endl;
            video_capture_release_frame(cap, &frame);
            continue;
        }

        // ---------------------------------------------------------
        // Display: Copy ICA1 to primary plane
        // ---------------------------------------------------------
        // Create non-owning view over primary plane's current draw buffer
        di1media::Image primary_img(
            primary.width(), primary.height(),
            primary.pa(), static_cast<uint8_t*>(primary.va()),
            di1media::VIDEO_FMT_ICA1, primary.size()
        );

        // Hardware copy via iCatCv
        if (di1media::image_copy(&primary_img, &display_frame) != 0) {
            std::cerr << "Warning: Display copy failed" << std::endl;
        }

        // ---------------------------------------------------------
        // OSD: Draw FPS on overlay
        // ---------------------------------------------------------
        vgaux_clear(VGAUX_BLACK);
        
        // Draw FPS text
        vgaux_color(VGAUX_WHITE, VGAUX_GREEN, 1.0f, 1.0f);
        char fps_text[64];
        std::snprintf(fps_text, sizeof(fps_text), "FPS: %.1f", current_fps);
        vgaux_drawText(nullptr, fps_text, 20.0f, 40.0f, 2.0f);

        // Draw resolution info
        vgaux_color(VGAUX_WHITE, VGAUX_WHITE, 1.0f, 1.0f);
        char res_text[128];
        std::snprintf(res_text, sizeof(res_text), "Camera: %dx%d ICA1 -> Display: %dx%d ICA1 (zero-copy)", 
                     cam_width, cam_height, disp_width, disp_height);
        vgaux_drawText(nullptr, res_text, 20.0f, 80.0f, 1.5f);

        vgaux_color(VGAUX_WHITE, VGAUX_CYAN, 1.0f, 1.0f);
        vgaux_drawText(nullptr, "Di1Media Example Pattern - Press Ctrl+C to Exit", 20.0f, 120.0f, 1.2f);

        vgaux_swapbuffers();

        // ---------------------------------------------------------
        // Atomic commit (primary + OSD + alpha at vsync)
        // ---------------------------------------------------------
        if (scene.commit() != 0) {
            std::cerr << "Warning: Commit failed" << std::endl;
        }

        // ---------------------------------------------------------
        // Release camera buffer
        // ---------------------------------------------------------
        video_capture_release_frame(cap, &frame);

        // ---------------------------------------------------------
        // FPS calculation
        // ---------------------------------------------------------
        frame_count++;
        auto now = std::chrono::steady_clock::now();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time).count();
        
        if (elapsed_ms >= 1000) {
            current_fps = (frame_count * 1000.0f) / elapsed_ms;
            frame_count = 0;
            last_fps_time = now;
        }
    }

    std::cout << std::endl;

    // -------------------------------------------------------------------------
    // 6. Cleanup (reverse order)
    // -------------------------------------------------------------------------
    std::cout << "[6/6] Cleaning up..." << std::endl;

    vgaux_finalize();
    std::cout << "  vgaux finalized" << std::endl;

    alpha.release();
    osd.release();
    primary.release();
    std::cout << "  Display planes released" << std::endl;

    video_capture_stop(cap);
    video_capture_cleanup(cap);
    std::cout << "  Camera stopped & cleaned up" << std::endl;

    display_frame.free();
    std::cout << "  Display buffer freed" << std::endl;

    di1media::video_mem_terminate();
    std::cout << "  CMA terminated" << std::endl;

    std::cout << "Done. Goodbye!" << std::endl;
    return 0;
}