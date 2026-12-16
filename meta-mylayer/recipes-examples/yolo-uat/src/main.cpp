/*
 * Simple Camera Display Application
 * 
 * This is a beginner-friendly example that:
 * 1. Configures the ISP via media-ctl (required for iCatch cameras)
 * 2. Opens the board camera (V4L2)
 * 3. Captures video frames
 * 4. Displays them on the monitor (DRM/KMS primary plane only)
 * 5. Shows frame rate (FPS) in console
 * 
 * Uses Di1Media library:
 * - cv_mem: CMA memory management
 * - capture: V4L2 camera capture
 * - drm_plane: DRM/KMS display (primary plane only)
 * 
 * No NPU/A3000 inference, no OSD overlay - just pure camera -> display pipeline
 */

#include "capture.h"       // Camera capture (V4L2)
#include "drm_plane.h"     // Display (DRM/KMS)
#include "cv_mem.h"        // CMA memory management
#include "cv_image.h"      // Image wrapper (di1media::Image)
#include <iostream>
#include <chrono>
#include <thread>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// ============================================================
// Global flag for graceful shutdown (Ctrl+C handling)
// ============================================================
std::atomic<bool> g_running{true};

// Signal handler for Ctrl+C
void signal_handler(int signum) {
    (void)signum;
    g_running = false;
    std::cout << "\nShutting down..." << std::endl;
}

// Configure ISP via media-ctl (required for iCatch cameras)
bool configure_isp() {
    std::cout << "[ISP] Configuring ISP via media-ctl..." << std::endl;
    // For ICA1 format (YUV420), configure ISP0 output
    int ret = system("media-ctl -d /dev/media0 --set-v4l2 '\"ISP0\":0[fmt:Y8_1X8/1920x1080]'");
    if (ret != 0) {
        std::cerr << "Warning: media-ctl ISP config failed (ret=" << ret << ")" << std::endl;
        return false;
    }
    std::cout << "[ISP] ISP configured for ICA1 1920x1080" << std::endl;
    return true;
}

// ============================================================
// Main function
// ============================================================
int main() {
    // Register signal handler for graceful shutdown
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::cout << "=========================================" << std::endl;
    std::cout << "Simple Camera Display - Di1Media Demo" << std::endl;
    std::cout << "=========================================" << std::endl;

    // -------------------------------------------------------------------------
    // STEP 0: Configure ISP (MUST do before opening camera!)
    // -------------------------------------------------------------------------
    configure_isp();

    // -------------------------------------------------------------------------
    // STEP 1: Initialize CMA (Contiguous Memory Allocator)
    // -------------------------------------------------------------------------
    // CMA provides physically contiguous memory required by hardware
    // (camera, display, NPU). Must be called before allocating any hardware buffers.
    std::cout << "[1/4] Initializing CMA memory..." << std::endl;
    di1media::video_mem_init();
    std::cout << "      CMA initialized successfully" << std::endl;

    // -------------------------------------------------------------------------
    // STEP 2: Initialize Camera Capture
    // -------------------------------------------------------------------------
    // Opens the iCatch camera (/dev/video0) which outputs ICA1 format.
    // iCatch cameras require height aligned to 16 pixels (e.g., 1088 not 1080).
    std::cout << "[2/4] Opening camera..." << std::endl;
    
    const char* camera_device = "/dev/video0";
    uint32_t cam_format = V4L2_PIX_FMT_ICA1;    // iCatch camera format (hardware-friendly tiled YUV)
    uint32_t cam_width = 1920;
    uint32_t cam_height = 1088;  // MUST be 16-byte aligned for iCatch (1080 -> 1088)
    
    // Use video_capture_init_ex with configuration for better control
    video_capture_config_t cap_config = {
        .timeout_ms = 2000,          // Poll timeout in milliseconds
        .buffer_count = 4,           // Number of video buffers (4 for smooth pipeline)
        .memory_type = VIDEO_CAPTURE_MEMORY_AUTO,  // Auto: USERPTR -> MMAP fallback
        .fps = 30,                   // Target FPS
        .max_retries = 8             // Retries on timeout
    };
    
    // video_capture_init_ex creates and starts the camera capture
    video_capture_handle_t cam_handle = video_capture_init_ex(
        camera_device, cam_format, cam_width, cam_height, &cap_config
    );
    
    if (!cam_handle) {
        std::cerr << "ERROR: Failed to open camera at " << camera_device << "!" << std::endl;
        std::cerr << "Try: v4l2-ctl --list-devices" << std::endl;
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      Camera opened: " << cam_width << "x" << cam_height 
              << " format=ICA1 (iCatch)" << std::endl;

    // -------------------------------------------------------------------------
    // STEP 3: Initialize Display (DRM/KMS) - PRIMARY PLANE ONLY
    // -------------------------------------------------------------------------
    // Use the di1media DrmPlaneSurface wrapper for primary plane only.
    // No OSD, no alpha plane - just video.
    std::cout << "[3/4] Initializing display (primary plane only)..." << std::endl;
    
    int disp_width = cam_width;   // 1920
    int disp_height = cam_height; // 1088 (aligned for camera)
    std::cout << "      Display resolution: " << disp_width << "x" << disp_height << std::endl;

    // Create primary video plane (for camera frames)
    // Use ICA1 format (matches camera output - zero copy!)
    DrmPlaneSurface primary_fb;
    if (primary_fb.init(DrmPlaneSurface::PRIMARY, disp_width, disp_height, FCC_ICA1) != 0) {
        std::cerr << "ERROR: Failed to create primary video plane!" << std::endl;
        video_capture_cleanup(cam_handle);
        di1media::video_mem_terminate();
        return -1;
    }
    std::cout << "      Primary video plane created (ICA1 format)" << std::endl;

    // Initialize SceneManager for atomic commits
    SceneManager scene;
    scene.bind(&primary_fb);
    std::cout << "      SceneManager initialized" << std::endl;

    // -------------------------------------------------------------------------
    // STEP 4: Main Capture-Display Loop
    // -------------------------------------------------------------------------
    // Camera outputs ICA1 directly, display accepts ICA1 = ZERO COPY, ZERO CONVERSION!
    std::cout << "[4/4] Starting capture loop (Press Ctrl+C to exit)..." << std::endl;
    std::cout << "-----------------------------------------" << std::endl;

    // FPS calculation variables
    auto last_fps_time = std::chrono::steady_clock::now();
    int frame_count = 0;
    float current_fps = 0.0f;

    // For display cropping: iCatch buffers are 1088 but visible is 1080
    const int visible_height = 1080;

    // Main loop - runs until Ctrl+C pressed
    while (g_running) {
        // ---------------------------------------------------------
        // CAPTURE: Get frame from camera
        // ---------------------------------------------------------
        video_frame_t v4l2_frame = {};
        int ret = video_capture_get_frame(cam_handle, &v4l2_frame);
        
        if (ret != 0) {
            std::cerr << "Warning: Failed to capture frame (ret=" << ret << ")" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // ---------------------------------------------------------
        // DISPLAY: Copy camera frame directly to primary video plane
        // ---------------------------------------------------------
        // Camera outputs ICA1, display accepts ICA1 = NO CONVERSION NEEDED!
        // Wrap the V4L2 buffer in a di1media::Image (NO COPY - zero-copy!)
        di1media::Image camera_frame(
            v4l2_frame.width, v4l2_frame.height,
            v4l2_frame.paddr, static_cast<uint8_t*>(v4l2_frame.vaddr),
            di1media::VIDEO_FMT_ICA1, v4l2_frame.size
        );

        // Copy to the primary framebuffer's current draw buffer
        // Using hardware memcpy (physical address to physical address)
        void* fb_va = primary_fb.va();
        di1media::paddr_t fb_pa = primary_fb.pa();
        
        if (fb_va && fb_pa && camera_frame.pa) {
            // Hardware copy via iCatCv engine (fast, zero CPU)
            if (di1media::video_mem_memcpy(fb_pa, camera_frame.pa, camera_frame.size) != 0) {
                std::cerr << "Warning: Failed to copy to display buffer" << std::endl;
            }
        } else if (fb_va && camera_frame.va) {
            // Fallback: CPU copy
            std::memcpy(fb_va, camera_frame.va, camera_frame.size);
            MEM_SYNC_BARRIER;  // Ensure CPU write is visible to display hardware
        } else {
            std::cerr << "Warning: No accessible memory for display copy" << std::endl;
        }

        // Commit the primary plane to screen (atomic KMS commit via SceneManager)
        // This updates the primary plane at vsync
        if (scene.commit() != 0) {
            std::cerr << "Warning: Failed to commit display" << std::endl;
        }

        // ---------------------------------------------------------
        // CLEANUP: Return camera buffer to V4L2 queue
        // ---------------------------------------------------------
        video_capture_release_frame(cam_handle, &v4l2_frame);

        // ---------------------------------------------------------
        // FPS CALCULATION (print to console)
        // ---------------------------------------------------------
        frame_count++;
        auto now = std::chrono::steady_clock::now();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fps_time).count();
        
        // Update FPS every 1 second
        if (elapsed_ms >= 1000) {
            current_fps = (frame_count * 1000.0f) / elapsed_ms;
            std::cout << "\rFPS: " << current_fps << "  (frames: " << frame_count << ")    " << std::flush;
            frame_count = 0;
            last_fps_time = now;
        }
    }

    std::cout << std::endl;

    // ============================================================
    // CLEANUP: Release all resources
    // ============================================================
    std::cout << "\n-----------------------------------------" << std::endl;
    std::cout << "Cleaning up..." << std::endl;

    // Destroy display surfaces
    primary_fb.release();
    std::cout << "  Display surfaces destroyed" << std::endl;

    // Close camera
    video_capture_cleanup(cam_handle);
    std::cout << "  Camera closed" << std::endl;

    // Terminate CMA
    di1media::video_mem_terminate();
    std::cout << "  CMA terminated" << std::endl;

    std::cout << "Done. Goodbye!" << std::endl;
    return 0;
}