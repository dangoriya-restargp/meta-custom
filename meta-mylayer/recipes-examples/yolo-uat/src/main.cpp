/*
 * Board camera -> DRM display with a small VG AUX overlay.
 *
 * Startup order: load the OpenVG driver, initialize CMA, create the primary
 * plane, open the camera, initialize the OSD, then capture and display frames.
 *
 * CMA (Contiguous Memory Allocator) supplies memory that hardware can access.
 * The camera and DRM display use separate CMA buffers, so Di1Media copies each
 * frame between their physical addresses; this is not zero-copy. The app does
 * not use CPU memcpy for video frames. Direct scanout would require DMA-BUF
 * import support that the current capture and DRM APIs do not expose.
 */

#include "capture.h"
#include "cv_image.h"
#include "cv_mem.h"
#include "drm_plane.h"
#include "vgaux.h"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <sys/wait.h>
#include <unistd.h>

extern VGAUX_FONT DejaVuSansMono;

namespace yolo_uat {

struct CameraDisplayConfig {
    // Change these defaults to use a different camera mode or overlay size.
    const char* camera_device = "/dev/video0";
    uint32_t camera_width = 1920;
    uint32_t camera_height = 1088;
    uint32_t camera_buffer_count = 4;
    uint32_t osd_width = 1280;
    uint32_t osd_height = 720;
    const char* application_name = "YOLO-UAT Camera Display";
};

volatile sig_atomic_t g_running = 1;

/**
 * Owns every Di1Media resource used by the app.
 *
 * cleanup() is also called by the destructor, so early returns during
 * initialization release only the resources that were successfully created.
 */
struct AppResources {
    bool cma_initialized = false;
    bool primary_initialized = false;
    bool osd_initialized = false;
    bool alpha_initialized = false;
    bool vgaux_initialized = false;
    video_capture_handle_t camera = nullptr;
    DrmPlaneSurface primary;
    DrmPlaneSurface osd;
    DrmPlaneSurface alpha;
    std::unique_ptr<SceneManager> scene;

    /**
     * Release resources in reverse dependency order.
     *
     * VG AUX and the scene refer to DRM buffers, so they are destroyed before
     * the buffers. CMA is terminated last, after all CMA allocations are freed.
     */
    void cleanup() {
        scene.reset();
        if (vgaux_initialized) {
            vgaux_finalize();
            vgaux_initialized = false;
        }
        if (camera) {
            video_capture_cleanup(camera);
            camera = nullptr;
        }
        if (alpha_initialized) {
            alpha.release();
            alpha_initialized = false;
        }
        if (osd_initialized) {
            osd.release();
            osd_initialized = false;
        }
        if (primary_initialized) {
            primary.release();
            primary_initialized = false;
        }
        if (cma_initialized) {
            di1media::video_mem_terminate();
            cma_initialized = false;
        }
    }

    ~AppResources() {
        cleanup();
    }
};

void handle_signal(int) {
    // Request a graceful shutdown of the main processing loop.
    g_running = 0;
}

/**
 * VG AUX needs the DMP OpenVG kernel driver. Load it if boot did not.
 */
bool ensure_vg_kernel_module() {
    if (access("/sys/module/dmpvgkm", F_OK) == 0) {
        return true;
    }

    std::cout << "Loading dmpvgkm kernel module..." << std::endl;
    const int status = std::system("modprobe dmpvgkm");
    if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
        access("/sys/module/dmpvgkm", F_OK) != 0) {
        std::cerr << "ERROR: VG AUX requires dmpvgkm. Run as root or load it with "
                     "'modprobe dmpvgkm'."
                  << std::endl;
        return false;
    }
    return true;
}

/**
 * Create the camera-sized ICA1 DRM framebuffer that will be scanned out.
 */
bool initialize_primary_plane(AppResources& app, const CameraDisplayConfig& config) {
    if (app.primary.init(DrmPlaneSurface::PRIMARY,
                         config.camera_width, config.camera_height, FCC_ICA1) != 0) {
        std::cerr << "ERROR: Primary plane initialization failed" << std::endl;
        return false;
    }
    app.primary_initialized = true;
    return true;
}

/**
 * Open the board's ICA1 camera and let Di1Media manage its capture buffers.
 */
bool initialize_camera(AppResources& app, const CameraDisplayConfig& config) {
    std::cout << "Opening board camera " << config.camera_device << "..." << std::endl;

    video_capture_config_t camera_config{};
    camera_config.timeout_ms = 2000;
    camera_config.buffer_count = config.camera_buffer_count;
    camera_config.memory_type = VIDEO_CAPTURE_MEMORY_AUTO;

    app.camera = video_capture_init_ex(
        config.camera_device, V4L2_PIX_FMT_ICA1,
        config.camera_width, config.camera_height, &camera_config);
    if (!app.camera) {
        std::cerr << "ERROR: Camera initialization failed" << std::endl;
        return false;
    }

    std::cout << "Camera ready: " << config.camera_width << "x" << config.camera_height
              << " ICA1" << std::endl;
    return true;
}

/**
 * Allocate the RGB565/A8 surfaces used by VG AUX to render text.
 */
bool initialize_osd(AppResources& app, const CameraDisplayConfig& config) {
    std::cout << "Initializing OSD and alpha planes..." << std::endl;

    if (app.osd.init(DrmPlaneSurface::OSD,
                     config.osd_width, config.osd_height, FCC_RGB565) != 0) {
        std::cerr << "ERROR: OSD plane initialization failed" << std::endl;
        return false;
    }
    app.osd_initialized = true;

    if (app.alpha.init(DrmPlaneSurface::ALPHA,
                       config.osd_width, config.osd_height, FCC_ALPHA) != 0) {
        std::cerr << "ERROR: Alpha plane initialization failed" << std::endl;
        return false;
    }
    app.alpha_initialized = true;

    const uint32_t osd_width = app.osd.width();
    const uint32_t osd_height = app.osd.height();
    if (osd_width == 0 || osd_height == 0 ||
        osd_width != app.alpha.width() || osd_height != app.alpha.height()) {
        std::cerr << "ERROR: RGB and alpha OSD dimensions do not match" << std::endl;
        return false;
    }

    VGAUX_FRAMEBUFFER rgb[2] = {};
    VGAUX_FRAMEBUFFER a8[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        void* rgb_va = app.osd.get_vaddr(i);
        void* alpha_va = app.alpha.get_vaddr(i);
        const uintptr_t rgb_pa = app.osd.get_paddr(i);
        const uintptr_t alpha_pa = app.alpha.get_paddr(i);
        if (!rgb_va || !alpha_va || rgb_pa == 0 || alpha_pa == 0) {
            std::cerr << "ERROR: OSD CMA buffer address is invalid" << std::endl;
            return false;
        }

        // Clear old/uninitialized pixels before giving these buffers to VG AUX.
        std::memset(rgb_va, 0, app.osd.size());
        std::memset(alpha_va, 0, app.alpha.size());

        // VG AUX needs both the CPU address and physical CMA address per buffer.
        rgb[i].laddr = reinterpret_cast<uint64_t>(rgb_va);
        rgb[i].paddr = rgb_pa;
        a8[i].laddr = reinterpret_cast<uint64_t>(alpha_va);
        a8[i].paddr = alpha_pa;
    }
    MEM_SYNC_BARRIER;

    if (vgaux_initialize(osd_width, osd_height, 2, rgb, a8) != 0) {
        std::cerr << "ERROR: vgaux_initialize failed" << std::endl;
        return false;
    }
    app.vgaux_initialized = true;

    app.scene.reset(new (std::nothrow) SceneManager());
    if (!app.scene) {
        std::cerr << "ERROR: SceneManager allocation failed" << std::endl;
        return false;
    }
    return true;
}

/**
 * Copy one ICA1 frame from the camera's CMA buffer to the DRM CMA buffer.
 *
 * The wrappers allocate different buffers, so this is not zero-copy. This uses
 * Di1Media's physical-address copy API instead of a CPU memcpy in this app.
 */
bool copy_camera_frame(const video_frame_t& frame, DrmPlaneSurface& primary) {
    if (frame.format != V4L2_PIX_FMT_ICA1 || frame.size == 0 ||
        frame.paddr == 0 || frame.size > UINT32_MAX ||
        frame.width != primary.width() || frame.height != primary.height()) {
        std::cerr << "ERROR: Camera frame format, size, or dimensions are invalid" << std::endl;
        return false;
    }
    if (!primary.va() || primary.pa() == 0) {
        std::cerr << "ERROR: Primary CMA framebuffer is unavailable" << std::endl;
        return false;
    }

    di1media::Image source(
        frame.width, frame.height, frame.paddr,
        static_cast<uint8_t*>(frame.vaddr), di1media::VIDEO_FMT_ICA1,
        static_cast<uint32_t>(frame.size));
    di1media::Image destination(
        primary.width(), primary.height(), primary.pa(),
        static_cast<uint8_t*>(primary.va()), di1media::VIDEO_FMT_ICA1,
        primary.size());

    const int result = di1media::image_copy(&destination, &source);
    if (result != 0) {
        std::cerr << "ERROR: Di1Media CMA image_copy failed, ret=" << result << std::endl;
        return false;
    }
    return true;
}

/**
 * Draw the app name and latest measured display FPS into the OSD surfaces.
 */
void draw_overlay(const CameraDisplayConfig& config, float fps) {
    char fps_text[32];
    std::snprintf(fps_text, sizeof(fps_text), "FPS: %.1f", fps);

    vgaux_clear(VGAUX_BLACK);
    vgaux_color(VGAUX_CYAN, VGAUX_WHITE, 1.0f, 1.0f);
    vgaux_drawStrokeRect(16.0f, 16.0f, 420.0f, 100.0f);
    vgaux_drawText(&DejaVuSansMono, config.application_name, 28.0f, 56.0f, 20.0f);
    vgaux_drawText(&DejaVuSansMono, fps_text, 28.0f, 94.0f, 20.0f);
    vgaux_swapbuffers();
}

/**
 * Atomically show the latest primary video frame and OSD frame together.
 */
int commit_display(AppResources& app) {
    app.scene->clear();
    if (app.scene->bind(&app.primary) != 0 ||
        app.scene->bind(&app.osd) != 0 ||
        app.scene->bind(&app.alpha) != 0) {
        std::cerr << "ERROR: Failed to bind DRM planes" << std::endl;
        return -1;
    }

    const int result = app.scene->commit();
    if (result != 0) {
        std::cerr << "ERROR: DRM scene commit failed, ret=" << result << std::endl;
    }
    return result;
}

/**
 * Capture, display, and measure FPS until the user presses Ctrl+C.
 *
 * Future YOLO-Coco processing can be added after a frame is captured and
 * before it is released; detection drawing can be added in draw_overlay().
 */
void run_camera_display(AppResources& app, const CameraDisplayConfig& config) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    auto fps_window_start = std::chrono::steady_clock::now();
    uint32_t frames_in_window = 0;
    float fps = 0.0f;

    std::cout << "Displaying camera with FPS overlay. Press Ctrl+C to exit."
              << std::endl;
    while (g_running) {
        video_frame_t frame{};
        // Getting a frame dequeues a driver buffer; release it after use so
        // the camera can recycle it for a future frame.
        if (video_capture_get_frame(app.camera, &frame) != 0) {
            std::cerr << "WARNING: Failed to capture frame" << std::endl;
            continue;
        }

        // Future inference stage: preprocess and run the model while this frame is valid.
        const bool copied = copy_camera_frame(frame, app.primary);
        video_capture_release_frame(app.camera, &frame);
        if (!copied) {
            continue;
        }

        draw_overlay(config, fps);
        if (commit_display(app) != 0) {
            break;
        }

        ++frames_in_window;
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - fps_window_start).count();
        if (elapsed_ms >= 1000) {
            // Count frames displayed during this one-second window.
            fps = frames_in_window * 1000.0f / elapsed_ms;
            std::cout << "\rFPS: " << fps << "    " << std::flush;
            frames_in_window = 0;
            fps_window_start = now;
        }
    }
    std::cout << std::endl;
}

}

int main() {
    std::cout << "=========================================" << std::endl;
    std::cout << "YOLO-UAT Camera Display" << std::endl;
    std::cout << "=========================================" << std::endl;

    if (!yolo_uat::ensure_vg_kernel_module()) {
        return 1;
    }

    yolo_uat::CameraDisplayConfig config;
    yolo_uat::AppResources app;
    // CMA must be ready before camera and DRM buffers are allocated.
    di1media::video_mem_init();
    app.cma_initialized = true;

    if (!yolo_uat::initialize_primary_plane(app, config) ||
        !yolo_uat::initialize_camera(app, config) ||
        !yolo_uat::initialize_osd(app, config)) {
        return 1;
    }

    yolo_uat::run_camera_display(app, config);
    return 0;
}
