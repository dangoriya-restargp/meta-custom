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
#include "yolo_detector.hpp"

#include <algorithm>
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
#include <string>
#include <vector>

extern VGAUX_FONT DejaVuSansMono;

namespace yolo_uat {

struct CameraDisplayConfig {
    // Change these defaults to use a different camera mode or overlay size.
    std::string model_path;
    const char* camera_device = "/dev/video0";
    uint32_t camera_width = 1920;
    uint32_t camera_height = 1088;
    uint32_t camera_buffer_count = 4;
    uint32_t osd_width = 1280;
    uint32_t osd_height = 720;
    const char* application_name = "YOLO-UAT Camera Display";
    // Original YOLOv2-Coco thresholds.
    float confidence_threshold = 0.25f;
    float nms_iou_threshold = 0.45f;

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
 * A3000 inference and VG AUX use separate kernel drivers.
 * Load both before initializing the model or OpenVG context.
 */
bool ensure_inference_kernel_modules() {
    for (const char* module_name : {"a3000", "dmpvgkm"}) {
        char sysfs_path[64];
        std::snprintf(sysfs_path, sizeof(sysfs_path),
                      "/sys/module/%s", module_name);
        if (access(sysfs_path, F_OK) == 0) {
            continue;
        }

        char command[128];
        std::snprintf(command, sizeof(command), "modprobe %s", module_name);
        const int status = std::system(command);
        if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
            access(sysfs_path, F_OK) != 0) {
            std::cerr << "ERROR: Required kernel module '" << module_name
                      << "' could not be loaded. Try 'modprobe " << module_name
                      << "' as root." << std::endl;
            return false;
        }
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
void draw_overlay(const CameraDisplayConfig& config,
                  const YoloDetector& detector,
                  const std::vector<Detection>& detections,
                  float fps) {
    char fps_text[32];
    std::snprintf(fps_text, sizeof(fps_text), "FPS: %.1f", fps);

    vgaux_clear(VGAUX_BLACK);
    vgaux_color(VGAUX_CYAN, VGAUX_WHITE, 1.0f, 1.0f);
    vgaux_drawStrokeRect(16.0f, 16.0f, 420.0f, 100.0f);
    vgaux_drawText(&DejaVuSansMono, config.application_name, 28.0f, 56.0f, 20.0f);
    vgaux_drawText(&DejaVuSansMono, fps_text, 28.0f, 94.0f, 20.0f);

    const float model_width = static_cast<float>(detector.model_width());
    const float model_height = static_cast<float>(detector.model_height());
    const float camera_width = static_cast<float>(config.camera_width);
    const float camera_height = static_cast<float>(config.camera_height);
    vgaux_lineWidth(3.0f);
    vgaux_color(VGAUX_CYAN, VGAUX_CYAN, 1.0f, 1.0f);
    for (const Detection& detection : detections) {
        // Direct model 416x416 -> original camera mapping, matching the
        // Windows cv2.resize(..., (416,416)) reference preprocessing.
        float x1 = detection.x1 / model_width * camera_width;
        float y1 = detection.y1 / model_height * camera_height;
        float x2 = detection.x2 / model_width * camera_width;
        float y2 = detection.y2 / model_height * camera_height;

        x1 = std::max(0.0f, std::min(camera_width, x1));
        y1 = std::max(0.0f, std::min(camera_height, y1));
        x2 = std::max(0.0f, std::min(camera_width, x2));
        y2 = std::max(0.0f, std::min(camera_height, y2));

        const float osd_x1 = x1 / camera_width * config.osd_width;
        const float osd_x2 = x2 / camera_width * config.osd_width;

        // Convert from top-left camera image coordinates to OpenVG coordinates,
        // whose origin is bottom-left and whose Y axis points upward.
        const float top_y = y1 / camera_height * config.osd_height;
        const float bottom_y = y2 / camera_height * config.osd_height;
        const float osd_bottom = config.osd_height - bottom_y;
        const float osd_box_height = bottom_y - top_y;

        vgaux_drawStrokeRect(
            osd_x1,
            osd_bottom,
            osd_x2 - osd_x1,
            osd_box_height);

        if (detection.class_id >= 0 &&
            detection.class_id < detector.num_classes()) {
            char label[64];
            std::snprintf(label, sizeof(label), "%s %.0f%%",
                          detector.class_name(detection.class_id),
                          detection.confidence * 100.0f);
            // Put labels above the box. Clamp the label position inside the OSD.
            float label_x = osd_x1;
            float label_y = osd_bottom + osd_box_height + 4.0f;
            if (label_y + 20.0f > config.osd_height) {
                label_y = osd_bottom - 22.0f;
            }
            label_x = std::max(0.0f, std::min(
                label_x, static_cast<float>(config.osd_width) - 240.0f));
            label_y = std::max(0.0f, label_y);

            vgaux_drawText(&DejaVuSansMono, label,
                           label_x, label_y, 18.0f);
        }
    }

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
void run_camera_display(AppResources& app,
                        YoloDetector& detector,
                        const CameraDisplayConfig& config) {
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

        std::vector<Detection> detections;
        di1media::Image camera_image(
            frame.width, frame.height, frame.paddr,
            static_cast<uint8_t*>(frame.vaddr),
            di1media::VIDEO_FMT_ICA1,
            static_cast<uint32_t>(frame.size));
        detector.detect(camera_image, detections);

        const bool copied = copy_camera_frame(frame, app.primary);
        video_capture_release_frame(app.camera, &frame);
        if (!copied) {
            continue;
        }

        draw_overlay(config, detector, detections, fps);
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

int main(int argc, char* argv[]) {
    std::cout << "=========================================" << std::endl;
    std::cout << "YOLO-UAT YOLOv2-COCO Camera Detection" << std::endl;
    std::cout << "=========================================" << std::endl;

    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <yolov2-coco-model.bin>" << std::endl;
        return 1;
    }

    if (!yolo_uat::ensure_inference_kernel_modules()) {
        return 1;
    }

    yolo_uat::CameraDisplayConfig config;
    config.model_path = argv[1];
    config.application_name = "YOLO-UAT YOLOv2-COCO";
    yolo_uat::AppResources app;
    // CMA must be ready before camera and DRM buffers are allocated.
    di1media::video_mem_init();
    app.cma_initialized = true;

    if (!yolo_uat::initialize_primary_plane(app, config) ||
        !yolo_uat::initialize_camera(app, config) ||
        !yolo_uat::initialize_osd(app, config)) {
        return 1;
    }

    yolo_uat::YoloDetector detector(
        config.model_path,
        config.confidence_threshold,
        config.nms_iou_threshold,
        100);
    if (!detector.is_ready()) {
        std::cerr << "ERROR: " << detector.last_error() << std::endl;
        return 1;
    }

    std::cout << "YOLOv2-COCO model ready: " << config.model_path << std::endl;
    yolo_uat::run_camera_display(app, detector, config);
    return 0;
}
