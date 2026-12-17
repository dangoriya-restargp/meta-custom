#include "capture.h"
#include "cv_image.h"
#include "cv_mem.h"
#include "drm_plane.h"
#include "vgaux.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <new>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>

extern VGAUX_FONT DejaVuSansMono;

namespace {

std::atomic<bool> running{true};

void handle_signal(int) {
    running = false;
}

bool ensure_vg_kernel_module() {
    if (access("/sys/module/dmpvgkm", F_OK) == 0) {
        return true;
    }

    std::cout << "Loading required dmpvgkm kernel module..." << std::endl;
    const int status = std::system("modprobe dmpvgkm");
    if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
        access("/sys/module/dmpvgkm", F_OK) != 0) {
        std::cerr << "ERROR: dmpvgkm is required for VG AUX. Load it with "
                     "'modprobe dmpvgkm' and run as root."
                  << std::endl;
        return false;
    }
    return true;
}

bool copy_capture_frame_to_primary(DrmPlaneSurface& primary, const video_frame_t& frame) {
    if (frame.format != V4L2_PIX_FMT_ICA1 || frame.size == 0 ||
        (!frame.vaddr && frame.paddr == 0)) {
        std::cerr << "[CAMERA] Invalid or unsupported captured frame" << std::endl;
        return false;
    }

    void* dst_va = primary.va();
    const uintptr_t dst_pa = primary.pa();
    if (!dst_va || dst_pa == 0) {
        std::cerr << "[DISPLAY] Primary framebuffer address unavailable" << std::endl;
        return false;
    }

    di1media::Image src(
        frame.width, frame.height, frame.paddr,
        static_cast<uint8_t*>(frame.vaddr), di1media::VIDEO_FMT_ICA1,
        static_cast<uint32_t>(frame.size));
    di1media::Image dst(
        primary.width(), primary.height(), dst_pa,
        static_cast<uint8_t*>(dst_va), di1media::VIDEO_FMT_ICA1,
        primary.size());

    if (src.width != dst.width || src.height != dst.height) {
        if (src.pa == 0) {
            std::cerr << "[DISPLAY] Cannot resize a frame without a physical address" << std::endl;
            return false;
        }
        const int ret = di1media::image_resize_keepaspect(&dst, &src);
        if (ret != 0) {
            std::cerr << "[DISPLAY] image_resize_keepaspect failed, ret=" << ret << std::endl;
            return false;
        }
        return true;
    }

    if (src.pa != 0) {
        const int ret = di1media::image_copy(&dst, &src);
        if (ret != 0) {
            std::cerr << "[DISPLAY] image_copy failed, ret=" << ret << std::endl;
            return false;
        }
        return true;
    }

    const size_t bytes = std::min(static_cast<size_t>(frame.size),
                                  static_cast<size_t>(primary.size()));
    if (bytes == 0) {
        std::cerr << "[DISPLAY] Captured frame is empty" << std::endl;
        return false;
    }
    std::memcpy(dst_va, frame.vaddr, bytes);
    MEM_SYNC_BARRIER;
    return true;
}

int commit_planes(SceneManager& scene, DrmPlaneSurface& primary,
                  DrmPlaneSurface& osd, DrmPlaneSurface& alpha) {
    scene.clear();
    if (scene.bind(&primary) != 0 ||
        scene.bind(&osd) != 0 ||
        scene.bind(&alpha) != 0) {
        std::cerr << "[DRM] Failed to bind display planes" << std::endl;
        return -1;
    }

    const int ret = scene.commit();
    if (ret != 0) {
        std::cerr << "[DRM] Scene commit failed, ret=" << ret << std::endl;
        return -1;
    }
    return 0;
}

}

int main() {
    constexpr uint32_t camera_width = 1920;
    constexpr uint32_t camera_height = 1088;
    constexpr uint32_t osd_width = 1280;
    constexpr uint32_t osd_height = 720;

    std::cout << "=========================================" << std::endl;
    std::cout << "YOLO-UAT Camera Display" << std::endl;
    std::cout << "=========================================" << std::endl;

    if (!ensure_vg_kernel_module()) {
        return 1;
    }

    std::cout << "[1/5] Initializing CMA..." << std::endl;
    di1media::video_mem_init();

    video_capture_handle_t camera = nullptr;
    DrmPlaneSurface primary;
    DrmPlaneSurface osd;
    DrmPlaneSurface alpha;
    std::unique_ptr<SceneManager> scene;
    bool primary_ready = false;
    bool osd_ready = false;
    bool alpha_ready = false;
    bool vgaux_ready = false;

    const auto cleanup = [&]() {
        scene.reset();
        if (vgaux_ready) {
            vgaux_finalize();
            vgaux_ready = false;
        }
        if (camera) {
            video_capture_cleanup(camera);
            camera = nullptr;
        }
        if (alpha_ready) {
            alpha.release();
        }
        if (osd_ready) {
            osd.release();
        }
        if (primary_ready) {
            primary.release();
        }
        di1media::video_mem_terminate();
    };

    std::cout << "[2/5] Initializing primary plane..." << std::endl;
    if (primary.init(DrmPlaneSurface::PRIMARY, camera_width, camera_height, FCC_ICA1) != 0) {
        std::cerr << "ERROR: Primary plane initialization failed" << std::endl;
        cleanup();
        return 1;
    }
    primary_ready = true;

    std::cout << "[3/5] Opening board camera /dev/video0..." << std::endl;
    video_capture_config_t camera_config{};
    camera_config.timeout_ms = 2000;
    camera_config.buffer_count = 4;
    camera_config.memory_type = VIDEO_CAPTURE_MEMORY_AUTO;

    camera = video_capture_init_ex(
        "/dev/video0", V4L2_PIX_FMT_ICA1, camera_width, camera_height, &camera_config);
    if (!camera) {
        std::cerr << "ERROR: Failed to initialize the board camera" << std::endl;
        cleanup();
        return 1;
    }

    std::cout << "[4/5] Initializing OSD and alpha planes..." << std::endl;
    if (osd.init(DrmPlaneSurface::OSD, osd_width, osd_height, FCC_RGB565) != 0) {
        std::cerr << "ERROR: OSD plane initialization failed" << std::endl;
        cleanup();
        return 1;
    }
    osd_ready = true;

    if (alpha.init(DrmPlaneSurface::ALPHA, osd_width, osd_height, FCC_ALPHA) != 0) {
        std::cerr << "ERROR: Alpha plane initialization failed" << std::endl;
        cleanup();
        return 1;
    }
    alpha_ready = true;

    VGAUX_FRAMEBUFFER rgb[2] = {};
    VGAUX_FRAMEBUFFER a8[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        void* rgb_va = osd.get_vaddr(i);
        void* alpha_va = alpha.get_vaddr(i);
        const uintptr_t rgb_pa = osd.get_paddr(i);
        const uintptr_t alpha_pa = alpha.get_paddr(i);
        if (!rgb_va || !alpha_va || rgb_pa == 0 || alpha_pa == 0) {
            std::cerr << "ERROR: OSD framebuffer address unavailable at index " << i << std::endl;
            cleanup();
            return 1;
        }

        std::memset(rgb_va, 0, osd.size());
        std::memset(alpha_va, 0, alpha.size());
        rgb[i].laddr = reinterpret_cast<uint64_t>(rgb_va);
        rgb[i].paddr = rgb_pa;
        a8[i].laddr = reinterpret_cast<uint64_t>(alpha_va);
        a8[i].paddr = alpha_pa;
    }
    MEM_SYNC_BARRIER;

    std::cout << "Initializing VG AUX at " << osd_width << "x" << osd_height << "..."
              << std::endl;
    const int vgaux_result = vgaux_initialize(osd_width, osd_height, 2, rgb, a8);
    if (vgaux_result != 0) {
        std::cerr << "ERROR: vgaux_initialize failed, ret=" << vgaux_result << std::endl;
        cleanup();
        return 1;
    }
    vgaux_ready = true;

    scene.reset(new (std::nothrow) SceneManager());
    if (!scene) {
        std::cerr << "ERROR: SceneManager allocation failed" << std::endl;
        cleanup();
        return 1;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    auto fps_window_start = std::chrono::steady_clock::now();
    uint32_t frames_in_window = 0;
    float fps = 0.0f;

    std::cout << "[5/5] Displaying camera and FPS. Press Ctrl+C to exit." << std::endl;
    while (running) {
        video_frame_t frame{};
        if (video_capture_get_frame(camera, &frame) != 0) {
            std::cerr << "[CAMERA] Failed to get frame" << std::endl;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        const bool copied = copy_capture_frame_to_primary(primary, frame);
        if (copied) {
            ++frames_in_window;
            const auto now = std::chrono::steady_clock::now();
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - fps_window_start).count();
            if (elapsed >= 1000) {
                fps = frames_in_window * 1000.0f / elapsed;
                frames_in_window = 0;
                fps_window_start = now;
            }

            char fps_text[48];
            std::snprintf(fps_text, sizeof(fps_text), "FPS: %.1f", fps);
            vgaux_clear(VGAUX_BLACK);
            vgaux_color(VGAUX_CYAN, VGAUX_WHITE, 1.0f, 1.0f);
            vgaux_drawStrokeRect(16.0f, 16.0f, 420.0f, 100.0f);
            vgaux_drawText(&DejaVuSansMono, "YOLO-UAT Camera Display",
                           28.0f, 56.0f, 20.0f);
            vgaux_drawText(&DejaVuSansMono, fps_text, 28.0f, 94.0f, 20.0f);
            vgaux_swapbuffers();

            if (commit_planes(*scene, primary, osd, alpha) != 0) {
                video_capture_release_frame(camera, &frame);
                break;
            }
        }
        video_capture_release_frame(camera, &frame);
    }

    cleanup();
    return 0;
}
