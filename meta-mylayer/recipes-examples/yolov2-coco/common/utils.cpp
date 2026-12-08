/* Copyright (c) 2025 Digital Media Professionals Inc. All rights reserved. */
#include "utils.hpp"
#include <iostream>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <new>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <iomanip>
#include <ctime>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <linux/videodev2.h>
#include "capture.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <VG/vgext.h>
#include "vgaux.h"
#include "oswrap_utils.h"

#define FONT_SIZE 12.0f
#define DEFAULT_WIDTH  640
#define DEFAULT_HEIGHT 360
static bool _osd_initialized = false;
static int _osd_fb_width = 0;
static int _osd_fb_height = 0;
// Primary (video) plane's actual buffer size
static int _primary_fb_width = 0;
static int _primary_fb_height = 0;
static DrmPlaneSurface *g_osd_fb = nullptr;
static DrmPlaneSurface *g_alpha_fb = nullptr;
static SceneManager *g_scene_manager = nullptr;
static uint32_t g_osd_stride_bytes = 0;
static uint8_t *g_osd_flip_row = NULL;
static size_t g_osd_flip_row_size = 0;
extern VGAUX_FONT DejaVuSansMono;
extern VGAUX_FONT NotoSansJP;   // Japanese subset embedded in vgaux (kana only, no kanji)

// A font loaded at OSD init through FreeType. Override with A3000_OSD_JP_FONT. It has to
// cover Latin as well as Japanese: a CJK-only fallback face such as DroidSansFallbackFull
// has no cmap entry for ASCII, and every glyph it misses is drawn as .notdef, so prompts
// like "you> " came out as a row of boxes next to perfectly rendered kanji.
#define OSD_JP_FONT_DEFAULT "/media/diskd/fonts/NotoSansCJK-Regular.ttc"
static bool _osd_ft_ready = false;

#define LABEL_NAME_LENGTH 64
static  char g_label_names_coco[][LABEL_NAME_LENGTH] = {
	"person", "bicycle", "car", "motorcycle", "airplane", "bus", "train",
	"truck", "boat", "traffic light", "fire hydrant", "stop sign",
	"parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
	"elephant", "bear", "zebra", "giraffe", "backpack", "umbrella",
	"handbag", "tie", "suitcase", "frisbee", "skis", "snowboard",
	"sports ball", "kite", "baseball bat", "baseball glove", "skateboard",
	"surfboard", "tennis racket", "bottle", "wine glass", "cup", "fork",
	"knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
	"broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair",
	"couch", "potted plant", "bed", "dining table", "toilet", "tv",
	"laptop", "mouse", "remote", "keyboard", "cell phone", "microwave",
	"oven", "toaster", "sink", "refrigerator", "book", "clock", "vase",
	"scissors", "teddy bear", "hair drier", "toothbrush"
};

static int g_osd_disable_checked = 0;
static int g_osd_disabled = 0;

bool is_osd_disabled() {
    if (!g_osd_disable_checked) {
        const char *env = getenv("DISABLE_OSD");
        if (env && (strcmp(env, "1") == 0 || strcmp(env, "true") == 0 || strcmp(env, "TRUE") == 0)) {
            g_osd_disabled = 1;
        }
        g_osd_disable_checked = 1;
    }
    return g_osd_disabled != 0;
}

std::string get_current_time_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t now_time = std::chrono::system_clock::to_time_t(now);
    std::tm tm_now;
#ifdef _WIN32
    localtime_s(&tm_now, &now_time);
#else
    localtime_r(&now_time, &tm_now);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_now, "%Y%m%d_%H%M%S");
    return oss.str();
}

std::vector<CameraInfo> detect_available_cameras() {
    std::vector<CameraInfo> cameras;

    // Scan for video devices /dev/video*
    for (int i = 0; i < 16; i++) {
        std::string device_path = "/dev/video" + std::to_string(i);

        // Try to open the device
        int fd = open(device_path.c_str(), O_RDWR);
        if (fd < 0) {
            continue; // Device doesn't exist or can't be opened
        }

        // Query device capabilities
        struct v4l2_capability cap;
        if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            // Check if it's a video capture device
            if (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) {
                CameraInfo cam_info;
                cam_info.device_path = device_path;
                cam_info.name = std::string(reinterpret_cast<const char*>(cap.card));
                cam_info.driver = std::string(reinterpret_cast<const char*>(cap.driver));

                // Determine priority based on camera type
                cam_info.priority = 100; // Default medium priority
                
                // First close the current fd before calling is_icatch_camera
                close(fd);
                fd = -1; // Mark as closed
                
                // Use the dedicated function to check if it's an ICATCH camera
                if (is_icatch_camera(device_path)) {
                    cam_info.priority = 200; // Lowest priority for ICATCH
                } else {
                    // For non-ICATCH cameras, check if they are likely USB devices
                    std::string name_lower = cam_info.name;
                    std::string driver_lower = cam_info.driver;
                    std::transform(name_lower.begin(), name_lower.end(), name_lower.begin(), ::tolower);
                    std::transform(driver_lower.begin(), driver_lower.end(), driver_lower.begin(), ::tolower);

                    // Common USB camera patterns
                    if (driver_lower.find("uvc") != std::string::npos ||
                        driver_lower.find("usb") != std::string::npos ||
                        name_lower.find("webcam") != std::string::npos ||
                        name_lower.find("camera") != std::string::npos) {
                        cam_info.priority = 10; // High priority for USB cameras
                    } else {
                        cam_info.priority = 50; // Medium priority for other cameras
                    }
                }

                std::cout << "[CAMERA DETECT] Found camera: " << cam_info.device_path 
                         << " (" << cam_info.name << ", driver: " << cam_info.driver 
                         << ", priority: " << cam_info.priority << ")" << std::endl;

                cameras.push_back(cam_info);
            }
        }

        // Close fd only if it's still open
        if (fd >= 0) {
            close(fd);
        }
    }

    // Sort by priority (lower number = higher priority)
    std::sort(cameras.begin(), cameras.end(), 
              [](const CameraInfo& a, const CameraInfo& b) {
                  return a.priority < b.priority;
              });

    return cameras;
}

std::string select_best_camera() {
    std::vector<CameraInfo> cameras = detect_available_cameras();

    if (cameras.empty()) {
        std::cerr << "[CAMERA SELECT] No cameras found!" << std::endl;
        return "/dev/video0"; // Fallback to default
    }

    // Return the highest priority camera (first in sorted list)
    CameraInfo best_camera = cameras[0];
    std::cout << "[CAMERA SELECT] Selected camera: " << best_camera.device_path 
             << " (" << best_camera.name << ", priority: " << best_camera.priority << ")" << std::endl;

    return best_camera.device_path;
}

bool is_icatch_camera(const std::string& camera_path) {
    int fd = open(camera_path.c_str(), O_RDWR);
    if (fd < 0) {
        return false; // Can't open device, assume not ICATCH
    }

    struct v4l2_capability cap;
    bool is_icatch = false;

    if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
        std::string name = std::string(reinterpret_cast<const char*>(cap.card));
        std::string driver = std::string(reinterpret_cast<const char*>(cap.driver));

        std::transform(name.begin(), name.end(), name.begin(), ::tolower);
        std::transform(driver.begin(), driver.end(), driver.begin(), ::tolower);

        is_icatch = (name.find("icatch") != std::string::npos || 
                    driver.find("icatch") != std::string::npos);
    }

    close(fd);
    return is_icatch;
}

int format_to_video_format(uint32_t format, di1media::VIDEO_FMT* video_format)
{
    switch (format) {
        case V4L2_PIX_FMT_NV16:
            *video_format = di1media::VIDEO_FMT_YUV422;
            return 0;
        case V4L2_PIX_FMT_ICA1:
            *video_format = di1media::VIDEO_FMT_ICA1;
            return 0;
        case V4L2_PIX_FMT_YUYV:
            *video_format = di1media::VIDEO_FMT_YUYV422;
            return 0;
        default:
            std::cerr << "Unknown format " << std::hex << format << std::endl;
            return -1;
    }
    return 0;
}

void set_primary_framebuffer_size(int width, int height) {
    _primary_fb_width = width;
    _primary_fb_height = height;
}

static void clear_osd_buffer(DrmPlaneSurface* frame) {
    for (uint32_t i = 0; i < 2; i++) {
        void* vaddr = frame->get_vaddr(i);
        if (vaddr) {
            memset(vaddr, 0, frame->size());
            MEM_SYNC_BARRIER;
        }
    }
}

int osd_initialize(int osd_fb_width, int osd_fb_height) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        // Create and initialize OSD framebuffer
        g_osd_fb = new DrmPlaneSurface();
        if (g_osd_fb->init(DrmPlaneSurface::OSD, osd_fb_width, osd_fb_height, FCC_RGB565) != 0) {
            std::cerr << "OSD init failed (OSD framebuffer init)" << std::endl;
            delete g_osd_fb;
            g_osd_fb = nullptr;
            return -1;
        }
        clear_osd_buffer(g_osd_fb);

        // Create and initialize ALPHA framebuffer
        g_alpha_fb = new DrmPlaneSurface();
        if (g_alpha_fb->init(DrmPlaneSurface::ALPHA, osd_fb_width, osd_fb_height, FCC_ALPHA) != 0) {
            std::cerr << "OSD init failed (ALPHA framebuffer init)" << std::endl;
            g_osd_fb->release();
            delete g_osd_fb;
            g_osd_fb = nullptr;
            delete g_alpha_fb;
            g_alpha_fb = nullptr;
            return -1;
        }
        clear_osd_buffer(g_alpha_fb);

        _osd_fb_width = g_osd_fb->width();
        _osd_fb_height = g_osd_fb->height();

        // Get addresses from DrmPlaneSurface instances
        VGAUX_FRAMEBUFFER framebuffer[2] = { { 0, 0 }, { 0, 0 } };
        framebuffer[0].laddr = (uint64_t)g_osd_fb->get_vaddr(0);
        framebuffer[0].paddr = g_osd_fb->get_paddr(0);
        framebuffer[1].laddr = (uint64_t)g_osd_fb->get_vaddr(1);
        framebuffer[1].paddr = g_osd_fb->get_paddr(1);

        VGAUX_FRAMEBUFFER framebufferA8[2] = { { 0, 0 }, { 0, 0 } };
        framebufferA8[0].laddr = (uint64_t)g_alpha_fb->get_vaddr(0);
        framebufferA8[0].paddr = g_alpha_fb->get_paddr(0);
        framebufferA8[1].laddr = (uint64_t)g_alpha_fb->get_vaddr(1);
        framebufferA8[1].paddr = g_alpha_fb->get_paddr(1);

        if (vgaux_initialize(_osd_fb_width, _osd_fb_height, 2, framebuffer, framebufferA8) != 0) {
            std::cerr << "OSD init failed (vgaux_initialize)" << std::endl;
            g_osd_fb->release();
            g_alpha_fb->release();
            delete g_osd_fb;
            delete g_alpha_fb;
            g_osd_fb = nullptr;
            g_alpha_fb = nullptr;
            return -1;
        }

        // commit_planes() may have already lazily created this.
        if (!g_scene_manager) {
            g_scene_manager = new (std::nothrow) SceneManager();
        }
        if (!g_scene_manager) {
            std::cerr << "OSD init failed (SceneManager creation)" << std::endl;
            vgaux_finalize();
            g_osd_fb->release();
            g_alpha_fb->release();
            delete g_osd_fb;
            delete g_alpha_fb;
            g_osd_fb = nullptr;
            g_alpha_fb = nullptr;
            return -1;
        }

        _osd_initialized = true;
        // The FreeType font needs the VG context, so it is loaded here rather than at
        // startup. Missing is not an error: the embedded subset still draws kana.
        const char *ft = getenv("A3000_OSD_JP_FONT");
        if (ft == nullptr) ft = OSD_JP_FONT_DEFAULT;
        _osd_ft_ready = (vgaux_ft_init(ft) == 0);
        std::cout << (_osd_ft_ready ? "OSD JP font: " : "OSD JP font unavailable, kanji will "
                      "be dropped: ") << ft << std::endl;

        std::cout << "OSD initialized with size: " << _osd_fb_width << "x" << _osd_fb_height
                  << " stride=" << g_osd_stride_bytes << std::endl;
    }
    return 0;
}

void osd_clear() {
    if (is_osd_disabled()) {
        return;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return;
    }
    vgaux_clear(VGAUX_BLACK);
}

void deinit_osd() {
    // commit_planes() may have lazily created this even when OSD wasn't -- free it regardless.
    if (g_scene_manager) {
        delete g_scene_manager;
        g_scene_manager = nullptr;
    }
    if (!_osd_initialized) {
        return;
    }
    vgaux_finalize();

    if (g_osd_fb) {
        // Clear OSD before release
        clear_osd_buffer(g_osd_fb);
        g_osd_fb->release();
        delete g_osd_fb;
        g_osd_fb = nullptr;
    }
    if (g_alpha_fb) {
        // Clear OSD before release
        clear_osd_buffer(g_alpha_fb);
        g_alpha_fb->release();
        delete g_alpha_fb;
        g_alpha_fb = nullptr;
    }
    
    _osd_initialized = false;
    _osd_fb_width = 0;
    _osd_fb_height = 0;
    g_osd_stride_bytes = 0;
    if (g_osd_flip_row) {
        free(g_osd_flip_row);
        g_osd_flip_row = NULL;
        g_osd_flip_row_size = 0;
    }

    /* Finalize OS wrapper TBD move finalization to a dedicated function*/
    if(getOswrapInitializedState()) {   
        deallocateAllBuffers();
        osWrapperFinalize();
    }
}

int show_osd() {
    if (is_osd_disabled()) {
        return -1;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    vgaux_swapbuffers();
    return 0;
}

int commit_planes(bool flg_primary, bool flg_osd, DrmPlaneSurface* frame_buffer) {
    // Must not depend on OSD/alpha state -- absent under DISABLE_OSD=1.
    if (!g_scene_manager) {
        g_scene_manager = new (std::nothrow) SceneManager();
    }
    if (!g_scene_manager) {
        std::cerr << "[OSD] SceneManager creation failed" << std::endl;
        return -1;
    }

    g_scene_manager->clear();
    if (flg_primary) {
        if (!frame_buffer) {
            std::cerr << "[OSD] commit: flg_primary set but frame_buffer is null" << std::endl;
            return -1;
        }
        g_scene_manager->bind(frame_buffer);
    }
    if (flg_osd && g_osd_fb && g_alpha_fb) {
        g_scene_manager->bind(g_osd_fb);
        g_scene_manager->bind(g_alpha_fb);
    }
    int ret = g_scene_manager->commit();
    if (ret != 0) {
        std::cerr << "[OSD] SceneManager commit failed, ret=" << ret << std::endl;
        return -1;
    }
    return 0;
}

void osd_draw_background() {
    // Draw a full-screen black background to avoid green screen
    vgaux_color(VGAUX_BLACK, VGAUX_BLACK, 1.0f, 1.0f);
    vgaux_drawFillRect(0, 0, _osd_fb_width, _osd_fb_height);
}

static int osd_dump_raw_rgb(const std::string& path, const uint8_t* rgb_data, size_t data_size) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()){
        std::cerr << "ERROR: osd_dump: failed to open output file: " << path << std::endl;
        return -1;
    }
    ofs.write(reinterpret_cast<const char*>(rgb_data), data_size);
    if (!ofs) {
        std::cerr << "ERROR: osd_dump: failed to write output RAW RGB file: " << path << std::endl;
        return -1;
    }
    return 0;
}


// CPU fallback for osd_dump()'s hardware merge path: alpha-blends OSD (RGB565) over the primary
// frame (RGB888) per pixel. prim_rgb and out_rgb may be the same object (blending in place is
// safe). Assumes stride == width, which holds here since osd_dump() sizes everything to
// _osd_fb_width.
static void cpu_blend_osd_onto_primary(const di1media::Image &prim_rgb, const di1media::Image &osd_rgb565,
                                        const di1media::Image &alpha_u8, di1media::Image &out_rgb) {
    const uint16_t* osd_data = reinterpret_cast<const uint16_t*>(osd_rgb565.va);
    const uint8_t* alpha_data = alpha_u8.va;
    const int w = prim_rgb.width, h = prim_rgb.height;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const int i = y * w + x;

            // OSD RGB565 -> RGB888 conversion
            const uint16_t p = osd_data[i];
            const uint8_t osd_r = ((p >> 11) & 0x1F) * 255 / 31;
            const uint8_t osd_g = ((p >>  5) & 0x3F) * 255 / 63;
            const uint8_t osd_b = ( p        & 0x1F) * 255 / 31;

            // Alpha-blend OSD over primary using C8 alpha
            const uint8_t a = alpha_data[i];
            const uint8_t prim_r = prim_rgb.va[i * 3 + 0];
            const uint8_t prim_g = prim_rgb.va[i * 3 + 1];
            const uint8_t prim_b = prim_rgb.va[i * 3 + 2];
            out_rgb.va[i * 3 + 0] = (uint8_t)((osd_r * a + prim_r * (255 - a)) / 255);
            out_rgb.va[i * 3 + 1] = (uint8_t)((osd_g * a + prim_g * (255 - a)) / 255);
            out_rgb.va[i * 3 + 2] = (uint8_t)((osd_b * a + prim_b * (255 - a)) / 255);
        }
    }
}

int osd_dump(std::string& path, const DrmPlaneSurface* primary_frame, ImageDumpFormat format, DumpQuality quality) {
    if (!g_osd_fb || !g_alpha_fb) {
        std::cerr << "ERROR: osd_dump: OSD not initialized" << std::endl;
        return -1;
    }
    if (!primary_frame) {
        std::cerr << "ERROR: osd_dump: null primary frame" << std::endl;
        return -1;
    }
    if (!g_osd_fb->va() || !g_alpha_fb->va()) {
        std::cerr << "ERROR: osd_dump: null OSD/ALPHA pointer" << std::endl;
        return -1;
    }

    // Primary framebuffer is ICA1 but may not be at the OSD/ALPHA planes' own resolution.
    di1media::Image prim_input(primary_frame->width(), primary_frame->height(), primary_frame->pa(), static_cast<uint8_t*>(primary_frame->va()), di1media::VIDEO_FMT_ICA1);
    di1media::Image osd_image(_osd_fb_width, _osd_fb_height, g_osd_fb->pa(), static_cast<uint8_t*>(g_osd_fb->va()), di1media::VIDEO_FMT_RGB565);
    di1media::Image alpha_image(_osd_fb_width, _osd_fb_height, g_alpha_fb->pa(), static_cast<uint8_t*>(g_alpha_fb->va()), di1media::VIDEO_FMT_U8);

    // Exactly one of these ends up holding the merged result, whichever format the path taken
    // below naturally lands on -- each is allocated only if the path taken (or the output format's
    // own conversion need) actually calls for it, instead of always paying for both up front.
    di1media::Image merged_rgb;
    di1media::Image merged_yuv422;
    bool have_rgb = false;

    // HIGH (default): CPU blend below. LOW: try iCatCvMerge (hardware, fast) first -- it needs
    // YUV422, since RGB888 isn't a valid iCatCvMerge format. Anything else (the hardware call
    // itself failed -- icatcv SDK < 1.10, e.g. current OpenWrt BSP, or any other failure) falls
    // through to the single CPU blend below.
    bool hw_done = false;
    if (quality == DumpQuality::LOW) {
        di1media::Image prim_yuv422(_osd_fb_width, _osd_fb_height, di1media::VIDEO_FMT_YUV422);
        if (di1media::image_convert_copy(&prim_yuv422, &prim_input) != 0) {
            std::cerr << "ERROR: osd_dump: failed to resize primary frame to OSD resolution" << std::endl;
            return -1;
        }
        if (merged_yuv422.alloc(_osd_fb_width, _osd_fb_height, di1media::VIDEO_FMT_YUV422) != 0) {
            std::cerr << "ERROR: osd_dump: failed to allocate merged YUV422 buffer" << std::endl;
            return -1;
        }
        const di1media::ImageMergeSubSrc sub{&osd_image, &alpha_image, 0, 0};
        hw_done = (di1media::image_merge(&merged_yuv422, &prim_yuv422, &sub, 1) == 0);
        if (!hw_done) {
            static bool warned_hw_merge_failed = false;
            if (!warned_hw_merge_failed) {
                std::cerr << "WARNING: osd_dump: hardware image_merge failed (icatcv SDK < 1.10?); "
                             "falling back to the CPU blend path for this and subsequent dumps" << std::endl;
                warned_hw_merge_failed = true;
            }
        }
    }

    if (!hw_done) {
        // CPU blend, in RGB888 (its native space) -- resize straight into it instead of through
        // YUV422, avoiding lossy 4:2:2 chroma-subsampling round-trips.
        if (merged_rgb.alloc(_osd_fb_width, _osd_fb_height, di1media::VIDEO_FMT_RGB888) != 0) {
            std::cerr << "ERROR: osd_dump: failed to allocate merged RGB888 buffer" << std::endl;
            return -1;
        }
        if (di1media::image_convert_copy(&merged_rgb, &prim_input) != 0) {
            std::cerr << "ERROR: osd_dump: failed to resize primary frame to OSD resolution" << std::endl;
            return -1;
        }
        cpu_blend_osd_onto_primary(merged_rgb, osd_image, alpha_image, merged_rgb);
        have_rgb = true;
    }

    // Save output buffer to file in the specified format, allocating and converting to the other
    // buffer only if the path above didn't already land on the format this dump needs.
    int ret = -1;
    if (format == ImageDumpFormat::RAW_RGB) {
        if (!have_rgb) {
            if (merged_rgb.alloc(_osd_fb_width, _osd_fb_height, di1media::VIDEO_FMT_RGB888) != 0) {
                std::cerr << "ERROR: osd_dump: failed to allocate merged RGB888 buffer" << std::endl;
                return -1;
            }
            if (di1media::image_convert(&merged_rgb, &merged_yuv422) != 0) {
                std::cerr << "ERROR: osd_dump: failed to convert merged output to RGB888 for raw dump" << std::endl;
                return -1;
            }
        }
        ret = osd_dump_raw_rgb(path, merged_rgb.va, merged_rgb.size);
    } else if (format == ImageDumpFormat::JPEG) {
        if (have_rgb) {
            if (merged_yuv422.alloc(_osd_fb_width, _osd_fb_height, di1media::VIDEO_FMT_YUV422) != 0) {
                std::cerr << "ERROR: osd_dump: failed to allocate merged YUV422 buffer" << std::endl;
                return -1;
            }
            if (di1media::image_convert(&merged_yuv422, &merged_rgb) != 0) {
                std::cerr << "ERROR: osd_dump: failed to convert merged output to YUV422 for JPEG encoder" << std::endl;
                return -1;
            }
        }
        ret = di1media::write_jpeg_from_yuv422(path.c_str(), merged_yuv422.pa, merged_yuv422.width, merged_yuv422.height) ? 0 : -1;
        if (ret != 0) {
            std::cerr << "ERROR: osd_dump: failed to write JPEG file using JPEG encoder: " << path << std::endl;
        }
    } else {
        std::cerr << "ERROR: osd_dump: unknown format " << static_cast<int>(format) << std::endl;
        return -1;
    }

    if (ret == 0) {
       std::cout << "Merged OSD dump saved to " << path << std::endl;
    }

    return ret;
}

static VGfloat title_width = 0;
static VGfloat title_height = 0;
int draw_title(const std::string& title) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    const VGfloat font_size = (float)_osd_fb_width / DEFAULT_WIDTH * (FONT_SIZE + 2.0f);
    VGfloat text_len = vgaux_textLength(&DejaVuSansMono, title.c_str(), font_size);
    const int padding_x = 4;
    const int padding_y = 8;
    title_width = std::min<VGfloat>(_osd_fb_width, text_len + padding_x * 2);
    title_height = font_size + padding_y * 2;
    const int pos_y = _osd_fb_height - title_height;

    vgaux_color(VGAUX_BLACK, VGAUX_BLACK, 0.4f, 1.0f);
    vgaux_drawFillRect(0, pos_y, title_width, title_height);

    vgaux_drawText(&DejaVuSansMono, title.c_str(), padding_x + 1, pos_y + padding_y + 1, font_size);

    vgaux_text_color(VGAUX_GREEN, 1.0f);
    vgaux_drawText(&DejaVuSansMono, title.c_str(), padding_x, pos_y + padding_y, font_size);

    return 0;
}

int draw_output_classification(const std::string& predicted_label) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    vgaux_color(VGAUX_WHITE, VGAUX_GREEN, 1.0f, 1.0f);

    VGfloat l = vgaux_textLength(&DejaVuSansMono, predicted_label.c_str(), FONT_SIZE);
    int text_x = 10;
    int text_y = _osd_fb_height - (10 + FONT_SIZE);
    vgaux_drawFillRect(text_x, text_y, l + 2, FONT_SIZE + 4);
    vgaux_drawText(&DejaVuSansMono, predicted_label.c_str(), text_x + 1, text_y + 1, FONT_SIZE);

    show_osd();
    return 0;
}

void scale_bbox(const TopLeftCorner &input_box, TopLeftCorner &output_box, int input_width, int input_height, int output_width, int output_height, ScalingMode scalingMode, bool revert_transform) {
    // For inverse transform, compute scale/offset as if mapping output -> input
    const int src_width = revert_transform ? output_width : input_width;
    const int src_height = revert_transform ? output_height : input_height;
    const int dst_width = revert_transform ? input_width : output_width;
    const int dst_height = revert_transform ? input_height : output_height;

    float scale_x_candidate = (float)dst_width / src_width;
    float scale_y_candidate = (float)dst_height / src_height;
    float scale_x, scale_y, offset_x = 0, offset_y = 0;
    
    switch (scalingMode) {
        case ScalingMode::FIT_WITHIN: {
            // Use the SMALLEST scale factor to ensure everything fits (letterbox)
            scale_x = scale_y = std::min(scale_x_candidate, scale_y_candidate);

            // Calculate offsets to center the image
            offset_x = (dst_width - src_width * scale_x) / 2.0f;
            offset_y = (dst_height - src_height * scale_y) / 2.0f;
            break;
        }
        case ScalingMode::STRETCH_TO_FIT: {
            // Different scale factors - stretches to fill entire screen
            scale_x = (float)dst_width / src_width;
            scale_y = (float)dst_height / src_height;
            // No offsets needed
            break;
        }
        case ScalingMode::CROP_TO_FIT: {
            // Use the LARGEST scale factor to fill the screen (crop excess)
            scale_x = scale_y = std::max(scale_x_candidate, scale_y_candidate);

            // Calculate offsets to center the image
            offset_x = (dst_width - src_width * scale_x) / 2.0f;
            offset_y = (dst_height - src_height * scale_y) / 2.0f;
            break;
        }
        default:
            scale_x = scale_y = 1.0f;
            break;
    }
    /*  Transform the bounding box from input to output coordinates */
    if (revert_transform) {
        // Inverse transform: (x - offset) / scale
        output_box.x = (input_box.x - offset_x) / scale_x;
        output_box.y = (input_box.y - offset_y) / scale_y;
        output_box.w = input_box.w / scale_x;
        output_box.h = input_box.h / scale_y;
    } else {
        output_box.x = input_box.x * scale_x + offset_x;
        output_box.y = input_box.y * scale_y + offset_y;
        output_box.w = input_box.w * scale_x;
        output_box.h = input_box.h * scale_y;
    }
}

// Maps a point/box from original-captured-frame space into OSD screen pixel
// space. Goes through primary-plane space (where the video is actually
// keep-aspect letterboxed, see image_resize_keepaspect() in copy_buffer_to_frame_buffer()).
void scale_original_to_screen(const TopLeftCorner &original, TopLeftCorner &screen, int original_width, int original_height) {
    const int fb_width = (_primary_fb_width > 0) ? _primary_fb_width : _osd_fb_width;
    const int fb_height = (_primary_fb_height > 0) ? _primary_fb_height : _osd_fb_height;
    TopLeftCorner primary_coords;
    scale_bbox(original, primary_coords, original_width, original_height, fb_width, fb_height, ScalingMode::FIT_WITHIN, false);
    scale_bbox(primary_coords, screen, fb_width, fb_height, _osd_fb_width, _osd_fb_height, ScalingMode::STRETCH_TO_FIT, false);
}

void convert_bbox_format(const BoundingBox& input_box, BoundingBox& output_box, DetectionType target_type) {
    /* Same format */
    if (input_box.detectType == target_type) {
        output_box = input_box;
        return;
    }

    /* Convert to target format */
    if (target_type == DetectionTypeTopLeftCornerSize) {
        if (input_box.detectType == DetectionType2Corners) {
            output_box.top_left.x = input_box.two_corners.x1;
            output_box.top_left.y = input_box.two_corners.y1;
            output_box.top_left.w = input_box.two_corners.x2 - input_box.two_corners.x1;
            output_box.top_left.h = input_box.two_corners.y2 - input_box.two_corners.y1;
        } else if (input_box.detectType == DetectionTypeCenterSize) {
            output_box.top_left.x = input_box.one_point_size.x - input_box.one_point_size.w / 2.0f;
            output_box.top_left.y = input_box.one_point_size.y - input_box.one_point_size.h / 2.0f;
            output_box.top_left.w = input_box.one_point_size.w;
            output_box.top_left.h = input_box.one_point_size.h;
        }
    } else if (target_type == DetectionType2Corners) {
        if (input_box.detectType == DetectionTypeTopLeftCornerSize) {
            output_box.two_corners.x1 = input_box.top_left.x;
            output_box.two_corners.y1 = input_box.top_left.y;
            output_box.two_corners.x2 = input_box.top_left.x + input_box.top_left.w;
            output_box.two_corners.y2 = input_box.top_left.y + input_box.top_left.h;
        } else if (input_box.detectType == DetectionTypeCenterSize) {
            output_box.two_corners.x1 = input_box.one_point_size.x - input_box.one_point_size.w / 2.0f;
            output_box.two_corners.y1 = input_box.one_point_size.y - input_box.one_point_size.h / 2.0f;
            output_box.two_corners.x2 = input_box.one_point_size.x + input_box.one_point_size.w / 2.0f;
            output_box.two_corners.y2 = input_box.one_point_size.y + input_box.one_point_size.h / 2.0f;
        }
    } else if (target_type == DetectionTypeCenterSize) {
        if (input_box.detectType == DetectionTypeTopLeftCornerSize) {
            output_box.one_point_size.x = input_box.top_left.x + input_box.top_left.w / 2.0f;
            output_box.one_point_size.y = input_box.top_left.y + input_box.top_left.h / 2.0f;
            output_box.one_point_size.w = input_box.top_left.w;
            output_box.one_point_size.h = input_box.top_left.h;
        } else if (input_box.detectType == DetectionType2Corners) {
            output_box.one_point_size.x = (input_box.two_corners.x1 + input_box.two_corners.x2) / 2.0f;
            output_box.one_point_size.y = (input_box.two_corners.y1 + input_box.two_corners.y2) / 2.0f;
            output_box.one_point_size.w = input_box.two_corners.x2 - input_box.two_corners.x1;
            output_box.one_point_size.h = input_box.two_corners.y2 - input_box.two_corners.y1;
        }
    }

    output_box.detectType = target_type;
    output_box.score = input_box.score;
    output_box.label = input_box.label;
    output_box.angle_rad = input_box.angle_rad;
}

// Get the 4 corners of a bounding box in det-space, taking into account rotation angle
void get_bbox_corners(const BoundingBox& box, float corners_x[4], float corners_y[4]) {
    BoundingBox center_box{};
    convert_bbox_format(box, center_box, DetectionTypeCenterSize);
    const float cx = center_box.one_point_size.x, cy = center_box.one_point_size.y;
    const float hw = center_box.one_point_size.w / 2.0f, hh = center_box.one_point_size.h / 2.0f;
    const float local_x[4] = {-hw, hw, hw, -hw};   // TL, TR, BR, BL
    const float local_y[4] = {-hh, -hh, hh, hh};
    const float c = std::cos(box.angle_rad), s = std::sin(box.angle_rad);
    for (int i = 0; i < 4; ++i) {
        corners_x[i] = cx + local_x[i] * c - local_y[i] * s;
        corners_y[i] = cy + local_x[i] * s + local_y[i] * c;
    }
}

void get_bbox_sub_quad(const BoundingBox& box, float t0, float t1, float sub_x[4], float sub_y[4]) {
    float cx4[4], cy4[4]; // TL, TR, BR, BL
    get_bbox_corners(box, cx4, cy4);
    sub_x[0] = cx4[0] + (cx4[1] - cx4[0]) * t0; sub_y[0] = cy4[0] + (cy4[1] - cy4[0]) * t0; // TL
    sub_x[1] = cx4[0] + (cx4[1] - cx4[0]) * t1; sub_y[1] = cy4[0] + (cy4[1] - cy4[0]) * t1; // TR
    sub_x[2] = cx4[3] + (cx4[2] - cx4[3]) * t1; sub_y[2] = cy4[3] + (cy4[2] - cy4[3]) * t1; // BR
    sub_x[3] = cx4[3] + (cx4[2] - cx4[3]) * t0; sub_y[3] = cy4[3] + (cy4[2] - cy4[3]) * t0; // BL
}

// Transform a single bounding box from NN coordinates to original image to screen coordinates
static void transform_bbox(const BoundingBox& nn_box, BoundingBox& screen_box, ScalingMode scalingMode, int nn_input_width, int nn_input_height, int original_width, int original_height) {
    BoundingBox nn_box_tl = {}; // Initialize all fields to zero
    TopLeftCorner original_coords;
    /* We use the top left corner as default box coordinate representation */
    convert_bbox_format(nn_box, nn_box_tl, DetectionTypeTopLeftCornerSize);

    // Heuristic: if model outputs are normalized [0,1], scale to NN pixel space
    const float max_abs = std::max({
        std::abs(nn_box_tl.top_left.x),
        std::abs(nn_box_tl.top_left.y),
        std::abs(nn_box_tl.top_left.w),
        std::abs(nn_box_tl.top_left.h)
    });
    if (max_abs <= 2.0f) {
        nn_box_tl.top_left.x *= nn_input_width;
        nn_box_tl.top_left.y *= nn_input_height;
        nn_box_tl.top_left.w *= nn_input_width;
        nn_box_tl.top_left.h *= nn_input_height;
    }

    /* Copy nn_box_tl info to screen_box */
    screen_box = nn_box_tl;

    /* Revert bbox from NN to original image size coordinates */
    /* This step is crucial because the original image resolution and the screen resolution may differ */
    scale_bbox(nn_box_tl.top_left, original_coords, nn_input_width, nn_input_height,
               original_width, original_height, scalingMode, true);
    
    /* Scale bbox from original camera size to screen coordinates */
    scale_original_to_screen(original_coords, screen_box.top_left, original_width, original_height);
}

// Transforms + clips + Y-flips `box` into OSD screen space. Returns false if
// the box is degenerate/off-screen after clipping.
static bool compute_screen_box(const BoundingBox& box, int nn_input_width, int nn_input_height,
                                int original_width, int original_height, ScalingMode scaling_mode,
                                BoundingBox& screen_box) {
    transform_bbox(box, screen_box, scaling_mode, nn_input_width, nn_input_height, original_width, original_height);

    if (screen_box.top_left.x < 0) {
        screen_box.top_left.x = 0;
    }
    if (screen_box.top_left.y < 0) {
        screen_box.top_left.y = 0;
    }
    if (screen_box.top_left.x + screen_box.top_left.w > _osd_fb_width) screen_box.top_left.w = _osd_fb_width - screen_box.top_left.x;
    if (screen_box.top_left.y + screen_box.top_left.h > _osd_fb_height) screen_box.top_left.h = _osd_fb_height - screen_box.top_left.y;
    if (screen_box.top_left.w < 2 || screen_box.top_left.h < 2) return false;

    // OpenVG's origin is bottom-left, y increasing upward.
    screen_box.top_left.y = _osd_fb_height - (screen_box.top_left.y + screen_box.top_left.h);
    return true;
}

// Maps box's own 4 corners (get_bbox_corners, det-space) to OSD screen space, 
// point-wise, via the same two scale_bbox stages transform_bbox applies to a single rect 
static void compute_screen_quad(const BoundingBox& box, int nn_input_width, int nn_input_height,
                                 int original_width, int original_height, ScalingMode scaling_mode,
                                 float screen_x[4], float screen_y[4]) {
    float det_x[4], det_y[4];
    get_bbox_corners(box, det_x, det_y);
    for (int i = 0; i < 4; ++i) {
        TopLeftCorner p{det_x[i], det_y[i], 0.0f, 0.0f};
        TopLeftCorner orig_pt{}, screen_pt{};
        scale_bbox(p, orig_pt, nn_input_width, nn_input_height, original_width, original_height, scaling_mode, true);
        scale_original_to_screen(orig_pt, screen_pt, original_width, original_height);
        screen_x[i] = screen_pt.x;
        screen_y[i] = _osd_fb_height - screen_pt.y; // OpenVG origin bottom-left
    }
}

struct ScreenRotatedRect { float cx, cy, width, height, angle_deg; };

// Approximates a screen-space quad (qx/qy, TL/TR/BR/BL) as a clean rotated rectangle
static ScreenRotatedRect quad_to_rotated_rect(const float qx[4], const float qy[4]) {
    float ex = qx[1] - qx[0], ey = qy[1] - qy[0];
    float vx = qx[3] - qx[0], vy = qy[3] - qy[0];
    ScreenRotatedRect r;
    r.width = std::sqrt(ex * ex + ey * ey);
    r.height = std::sqrt(vx * vx + vy * vy);
    r.angle_deg = std::atan2(ey, ex) * 180.0f / (float)M_PI;
    r.cx = (qx[0] + qx[1] + qx[2] + qx[3]) / 4.0f;
    r.cy = (qy[0] + qy[1] + qy[2] + qy[3]) / 4.0f;
    return r;
}

int draw_bbox(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const BoundingBox& box, const std::string& label, LabelPosition label_position, float label_font_size) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    const VGfloat auto_font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;
    const VGfloat font_size = (label_font_size > 0.0f) ? label_font_size : auto_font_size;

    BoundingBox screen_box;
    if (!compute_screen_box(box, nn_input_width, nn_input_height, original_width, original_height, scaling_mode, screen_box)) {
        return 0;
    }

    // Label placement below still uses screen_box's axis-aligned envelope
    // even when the outline itself is drawn rotated -- kept upright/simple.
    constexpr float kAngleEpsilonRad = 0.0175f; // ~1 degree
    if (std::fabs(box.angle_rad) > kAngleEpsilonRad) {
        float qx[4], qy[4];
        compute_screen_quad(box, nn_input_width, nn_input_height, original_width, original_height, scaling_mode, qx, qy);
        ScreenRotatedRect r = quad_to_rotated_rect(qx, qy);
        vgaux_drawRectRotated(r.cx, r.cy, r.width, r.height, r.angle_deg, false);
    } else {
        vgaux_drawStrokeRect(screen_box.top_left.x, screen_box.top_left.y, screen_box.top_left.w, screen_box.top_left.h);
    }

    if (label.empty()) {
        return 0;
    }

    VGfloat text_length = vgaux_textLength(&DejaVuSansMono, label.c_str(), font_size);

    // Placement for a given EXPLICIT (non-AUTO) position -- AUTO below picks
    // which of these to use, it doesn't get its own geometry.
    auto place = [&](LabelPosition pos) -> std::pair<float, float> {
        switch (pos) {
            case LabelPosition::TOP:
                return { screen_box.top_left.x, screen_box.top_left.y + screen_box.top_left.h };
            case LabelPosition::LEFT:
                return { screen_box.top_left.x - (text_length + 2), screen_box.top_left.y };
            case LabelPosition::RIGHT:
                return { screen_box.top_left.x + screen_box.top_left.w, screen_box.top_left.y };
            case LabelPosition::BOTTOM:
            default:
                return { screen_box.top_left.x, screen_box.top_left.y - (font_size + 4) };
        }
    };

    LabelPosition effective = label_position;
    if (effective == LabelPosition::AUTO) {
        bool fits_bottom = (screen_box.top_left.y - (font_size + 4)) >= 0;
        bool fits_top    = (screen_box.top_left.y + screen_box.top_left.h + (font_size + 4)) <= _osd_fb_height;
        bool fits_right  = (screen_box.top_left.x + screen_box.top_left.w + text_length + 2) <= _osd_fb_width;
        bool fits_left   = (screen_box.top_left.x - (text_length + 2)) >= 0;
        if (fits_left)          effective = LabelPosition::LEFT;
        else if (fits_right)    effective = LabelPosition::RIGHT;
        else if (fits_bottom)   effective = LabelPosition::BOTTOM;
        else if (fits_top)      effective = LabelPosition::TOP;
        else                    effective = LabelPosition::BOTTOM;  // nothing fits cleanly; best-effort clamp below
    }

    float label_x, label_y;
    std::tie(label_x, label_y) = place(effective);
    if (label_x < 0) label_x = 0;
    if (label_y < 0) label_y = 0;
    if (label_x + text_length + 2 > _osd_fb_width) label_x = _osd_fb_width - (text_length + 2);
    if (label_y + font_size + 4 > _osd_fb_height) label_y = _osd_fb_height - (font_size + 4);

    vgaux_drawFillRect(label_x, label_y, text_length + 2, font_size + 4);
    vgaux_drawText(&DejaVuSansMono, label.c_str(), label_x + 1, label_y + 1, font_size);
    return 0;
}

int draw_text_overlay(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const BoundingBox& box, const std::string& text) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    BoundingBox screen_box;
    if (!compute_screen_box(box, nn_input_width, nn_input_height, original_width, original_height, scaling_mode, screen_box)) {
        return 0;
    }

    constexpr float kAngleEpsilonRad = 0.0175f; // ~1 degree
    const float padding = 4.0f;
    if (std::fabs(box.angle_rad) > kAngleEpsilonRad) {
        float qx[4], qy[4]; // TL, TR, BR, BL
        compute_screen_quad(box, nn_input_width, nn_input_height, original_width, original_height, scaling_mode, qx, qy);
        ScreenRotatedRect r = quad_to_rotated_rect(qx, qy);
        vgaux_drawRectRotated(r.cx, r.cy, r.width, r.height, r.angle_deg, true);

        if (text.empty()) {
            return 0;
        }
        if (r.width < 1.0f || r.height < 1.0f) return 0;

        // Edge vectors, not an assumed perpendicular: the quad approximated
        // by r can be a slight parallelogram under non-uniform NN/screen
        // scaling, so derive the run/down directions from it directly.
        float ux = (qx[1] - qx[0]) / r.width, uy = (qy[1] - qy[0]) / r.width;   // TL->TR: text run direction
        float perp_x = (qx[3] - qx[0]) / r.height, perp_y = (qy[3] - qy[0]) / r.height; // TL->BL: text "down" direction

        const float avail_w = std::max(1.0f, r.width - 2 * padding);
        const float avail_h = std::max(1.0f, r.height - 2 * padding);
        VGfloat unit_length = vgaux_textLength(&DejaVuSansMono, text.c_str(), 1.0f);
        float font_size = (unit_length > 0.0f) ? avail_w / unit_length : avail_h;
        font_size = std::max(4.0f, std::min(font_size, avail_h));

        // OpenVG glyph origin is the BASELINE, so the pivot must sit BELOW the
        // vertical center by an extra font_size, not above it.
        float vcenter = (r.height + font_size) / 2.0f;
        float text_x = qx[0] + padding * ux + vcenter * perp_x;
        float text_y = qy[0] + padding * uy + vcenter * perp_y;
        vgaux_drawTextRotated(&DejaVuSansMono, text.c_str(), text_x, text_y, font_size, r.angle_deg);
        return 0;
    }

    vgaux_drawFillRect(screen_box.top_left.x, screen_box.top_left.y, screen_box.top_left.w, screen_box.top_left.h);

    if (text.empty()) {
        return 0;
    }

    // vgaux_textLength() scales linearly with font size, so the size that
    // makes `text` exactly `avail_w` wide is a direct ratio, not a search.
    const float avail_w = std::max(1.0f, screen_box.top_left.w - 2 * padding);
    const float avail_h = std::max(1.0f, screen_box.top_left.h - 2 * padding);
    VGfloat unit_length = vgaux_textLength(&DejaVuSansMono, text.c_str(), 1.0f);
    float font_size = (unit_length > 0.0f) ? avail_w / unit_length : avail_h;
    font_size = std::max(4.0f, std::min(font_size, avail_h));

    float text_x = screen_box.top_left.x + padding;
    float text_y = screen_box.top_left.y + (screen_box.top_left.h - font_size) / 2.0f;
    vgaux_drawText(&DejaVuSansMono, text.c_str(), text_x, text_y, font_size);
    return 0;
}

int draw_output_bbox(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const std::vector<BoundingBox>& boxes, std::string input_mode, const std::string& fixed_label, LabelPosition label_position, float label_font_size) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    vgaux_color(VGAUX_WHITE, VGAUX_BLUE, 0.7f, 1.0f);
    vgaux_lineWidth(4.0f);
    const VGfloat auto_font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;
    const VGfloat font_size = (label_font_size > 0.0f) ? label_font_size : auto_font_size;

    for (auto box_it = boxes.rbegin(); box_it != boxes.rend(); ++box_it) {
        std::string label;
        if (fixed_label.empty()) {
            std::ostringstream oss;
            oss << g_label_names_coco[box_it->label] << " " << std::fixed << std::setprecision(3) << int(box_it->score * 100) << "%";
            label = oss.str();
        } else {
            label = fixed_label + std::to_string((int)(box_it->score * 100)) + "%";
        }
        draw_bbox(nn_input_width, nn_input_height, original_width, original_height, scaling_mode, *box_it, label, label_position, font_size);
    }

    return 0;
}

int draw_vbar(float x0, float y0, float x1, float y1, int original_width, int original_height, float bar_width_px) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    // Same original -> screen mapping as draw_output_bbox's second scale_bbox
    // stage, including the OpenVG vertical-flip (origin bottom-left), applied
    // point-wise so a tilted marker (x0,y0)!=(x1,y1) maps correctly too.
    TopLeftCorner p0{x0, y0, 0.0f, 0.0f}, p1{x1, y1, 0.0f, 0.0f};
    TopLeftCorner s0, s1;
    scale_original_to_screen(p0, s0, original_width, original_height);
    scale_original_to_screen(p1, s1, original_width, original_height);
    float sy0 = _osd_fb_height - s0.y, sy1 = _osd_fb_height - s1.y;

    std::cout << "Drawing vertical bar from (" << s0.x << ", " << sy0 << ") to (" << s1.x << ", " << sy1 << ")" << std::endl;

    vgaux_color(VGAUX_RED, VGAUX_RED, 1.0f, 1.0f);
    vgaux_drawLine(s0.x, sy0, s1.x, sy1);
    return 0;
}

static unsigned int convertPathFormat(drawing_utils::DrawBufferLoadingType drawBufferLoadingType){
    unsigned int vg_path_format;
    switch(drawBufferLoadingType){
        case drawing_utils::DrawBufferLoadingType::VG_STANDARD:
            vg_path_format = VG_PATH_FORMAT_STANDARD;
            break;
        case drawing_utils::DrawBufferLoadingType::VG_DIRECT_LOAD:
            vg_path_format = VG_PATH_DIRECT_LOAD_DMP;
            break;
        case drawing_utils::DrawBufferLoadingType::VG_DMP_NATIVE_DIRECT_LOAD:
            vg_path_format = VG_PATH_FORMAT_DMP_NATIVE_DIRECT_LOAD_DMP;
            break;
        default:
            vg_path_format = VG_PATH_FORMAT_DMP_NATIVE_DIRECT_LOAD_DMP;
            break;
    }
    return vg_path_format;
}

int draw_landmarks(int nn_input_width, int nn_input_height, int original_width, int original_height, const std::vector<FaceFeatures>& faceFeaturesList, drawing_utils::DrawModeBase & draw_params) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    /* Nothing to draw check */
    if (faceFeaturesList.empty()) {
        return 0;
    }

    static std::vector<VGfloat> point2D, pathDataVect;
    static void * previousDrawParamsPtr = nullptr;
    drawing_utils::PathDrawingStyles draw_style = draw_params.getPathDrawingStyles();
    VGPaintMode paint_mode = draw_style.fill_path ? VG_FILL_PATH : VG_STROKE_PATH;
    const drawing_utils::PathCommandPointIndex & pathSegmentsInfo = draw_params.getPathCommandPointIndex();
    unsigned int vg_path_format = convertPathFormat(draw_params.getDrawBufferLoadingType());
    unsigned int size_data_per_mesh = pathSegmentsInfo.point_indexes.size() * 2 * sizeof(VGfloat);

    /* Set drawing styles */
    vgaux_frame_color(draw_style.line_color, draw_style.line_alpha);
    vgaux_lineWidth(draw_style.line_width);

    const bool use_path_buffers = draw_params.usesPathBuffers();
    if (use_path_buffers) {
        if (draw_params.preparePathBuffers(size_data_per_mesh * faceFeaturesList.size(), previousDrawParamsPtr != &draw_params) != 0) {
            std::cerr << "Error: Failed to prepare per-draw-mode OpenVG path buffers." << std::endl;
            return -1;
        }
    } 
    
    // Update point2D and pathDataVect vectors
    if (previousDrawParamsPtr != &draw_params) {
        point2D.resize((faceFeaturesList[0].landmarks.size() / 3) * 2);
        pathDataVect.resize(pathSegmentsInfo.point_indexes.size() * 2);

        previousDrawParamsPtr = &draw_params;

        // std::cout << "Drawing " << pathSegmentsInfo.point_indexes.size() << " connections per mesh." << std::endl;
        // std::cout << "Path commands size: " << pathSegmentsInfo.path_commands.size() << std::endl;
    }

    for (unsigned int mesh_i = 0; mesh_i < faceFeaturesList.size(); ++mesh_i) {
        const auto& faceFeat = faceFeaturesList[mesh_i];
        /* Prepare landmark point data */
        for (size_t i = 0, j = 0; i < faceFeat.landmarks.size(); i += 3, j += 2) {
            TopLeftCorner original_coords;
            TopLeftCorner screen_coords;

            // Revert point from NN to original image size coordinates
            original_coords.x = faceFeat.landmarks[i] * faceFeat.roiBox.w;
            original_coords.y = faceFeat.landmarks[i + 1] * faceFeat.roiBox.h;

            // Offset by ROI position in original image
            original_coords.x += faceFeat.roiBox.x;
            original_coords.y += faceFeat.roiBox.y;

            // Scale point from original camera size to screen coordinates.
            scale_original_to_screen(original_coords, screen_coords, original_width, original_height);


            // Flip Y coordinate if OpenVG coordinate system is vertically flipped
            float y_vg = _osd_fb_height - (screen_coords.y);
            screen_coords.y = y_vg;

            point2D[j] = screen_coords.x;
            point2D[j + 1] = screen_coords.y;
        }

        for (size_t i = 0; i < pathSegmentsInfo.point_indexes.size(); i++) {
            pathDataVect[i * 2] = point2D[pathSegmentsInfo.point_indexes[i].index * 2] + pathSegmentsInfo.point_indexes[i].x_offset;
            pathDataVect[i * 2 + 1] = point2D[pathSegmentsInfo.point_indexes[i].index * 2 + 1] + pathSegmentsInfo.point_indexes[i].y_offset;
        }

        if (use_path_buffers) {
            if (draw_params.writePathData(mesh_i * size_data_per_mesh, pathDataVect.data(), size_data_per_mesh) != 0) {
                std::cerr << "Error: Failed to write to per-draw-mode OpenVG path data buffer." << std::endl;
                return -1;
            }

            const BUFFER_INFO *pathSegmentsBuffer = draw_params.getPathSegmentsBuffer();
            const BUFFER_INFO *pathDataBuffer = draw_params.getPathDataBuffer();
            if (pathSegmentsBuffer == nullptr || pathDataBuffer == nullptr) {
                std::cerr << "Error: Per-draw-mode OpenVG path buffers are not available." << std::endl;
                return -1;
            }

            /* Draw */
            vgaux_fastDrawPath(vg_path_format, pathSegmentsInfo.path_commands.size(),
                               (VGubyte *)pathSegmentsBuffer->logical_addr,
                               (const void *)((float*)pathDataBuffer->logical_addr + mesh_i * pathSegmentsInfo.point_indexes.size() * 2),
                               paint_mode);
        } else {
            vgaux_fastDrawPath(vg_path_format, pathSegmentsInfo.path_commands.size(), (VGubyte *)pathSegmentsInfo.path_commands.data(), (const void *)pathDataVect.data(), paint_mode);
        }
    }
    return 0;
}

// Memory usage utility functions
// Static variable to store baseline CMA usage at app startup
static long g_baseline_cma_mb = -1;  // -1 indicates not initialized

// Initialize baseline CMA memory usage - call this at app startup
void init_memory_baseline() {
    // Get initial CMA memory usage to use as baseline
    long cma_total_kb = 0, cma_free_kb = 0;
    std::ifstream meminfo("/proc/meminfo");
    if (meminfo.is_open()) {
        std::string line;
        while (std::getline(meminfo, line)) {
            if (line.find("CmaTotal:") == 0) {
                size_t pos = line.find_first_of("0123456789");
                if (pos != std::string::npos) {
                    cma_total_kb = std::stol(line.substr(pos));
                }
            }
            else if (line.find("CmaFree:") == 0) {
                size_t pos = line.find_first_of("0123456789");
                if (pos != std::string::npos) {
                    cma_free_kb = std::stol(line.substr(pos));
                }
            }
        }
        meminfo.close();
    }
    
    // Calculate baseline CMA usage (Total - Free = Used)
    if (cma_total_kb > 0 && cma_free_kb >= 0) {
        long cma_used_kb = cma_total_kb - cma_free_kb;
        g_baseline_cma_mb = cma_used_kb / 1024;  // Convert KB to MB
        std::cout << "CMA baseline initialized: " << g_baseline_cma_mb << "MB" << std::endl;
    }
    else {
        g_baseline_cma_mb = 0;
        std::cout << "CMA baseline could not be read, defaulting to 0MB" << std::endl;
    }
}

MemoryInfo get_memory_usage() {
    MemoryInfo info;
    
    // Get current process memory usage from /proc/self/status
    std::ifstream status("/proc/self/status");
    if (status.is_open()) {
        std::string line;
        while (std::getline(status, line)) {
            if (line.find("VmRSS:") == 0) {  // Physical memory usage
                size_t pos = line.find_first_of("0123456789");
                if (pos != std::string::npos) {
                    long rss_kb = std::stol(line.substr(pos));
                    info.general_mb = rss_kb / 1024;  // Convert KB to MB
                }
            }
        }
        status.close();
    }
    
    // Get CMA memory usage - calculate used memory from total and free
    long cma_total_kb = 0, cma_free_kb = 0;
    std::ifstream meminfo("/proc/meminfo");
    if (meminfo.is_open()) {
        std::string line;
        while (std::getline(meminfo, line)) {
            if (line.find("CmaTotal:") == 0) {
                size_t pos = line.find_first_of("0123456789");
                if (pos != std::string::npos) {
                    cma_total_kb = std::stol(line.substr(pos));
                }
            }
            else if (line.find("CmaFree:") == 0) {
                size_t pos = line.find_first_of("0123456789");
                if (pos != std::string::npos) {
                    cma_free_kb = std::stol(line.substr(pos));
                }
            }
        }
        meminfo.close();
    }
    
    // Calculate CMA usage (Total - Free = Used)
    if (cma_total_kb > 0 && cma_free_kb >= 0) {
        long cma_used_kb = cma_total_kb - cma_free_kb;
        long current_cma_mb = cma_used_kb / 1024;  // Convert KB to MB
        
        // Calculate app-specific CMA usage by subtracting baseline
        if (g_baseline_cma_mb >= 0) {
            info.cma_mb = current_cma_mb - g_baseline_cma_mb;
            // Ensure we don't show negative values
            if (info.cma_mb < 0) {
                info.cma_mb = 0;
            }
        }
        else {
            // Fallback if baseline not initialized
            info.cma_mb = current_cma_mb;
        }
    }
    
    return info;
}

// hwmon numbering depends on probe order, so look the SoC sensor up by name.
// Falls back to hwmon0 for kernels that register it under another name.
static std::string find_di1_temperature_path() {
    static std::string cached;
    if (!cached.empty()) {
        return cached;
    }
    DIR* dir = opendir("/sys/class/hwmon");
    if (dir) {
        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (strncmp(entry->d_name, "hwmon", 5) != 0) {
                continue;
            }
            std::string base = std::string("/sys/class/hwmon/") + entry->d_name;
            std::ifstream name_file(base + "/name");
            std::string name;
            if (name_file >> name && name == "icatch_sys_temp") {
                cached = base + "/temp1_input";
                break;
            }
        }
        closedir(dir);
    }
    return cached.empty() ? std::string("/sys/class/hwmon/hwmon0/temp1_input") : cached;
}

int get_di1_temperature() {
    // The temperature is in millidegrees Celsius, so we divide by 1000
    // WARNING: This function performs file I/O and takes 3-4ms per call
    // Consider caching the result or calling less frequently for performance-critical applications
    const std::string path = find_di1_temperature_path();
    std::ifstream temp_file(path);
    if (!temp_file.is_open()) {
        std::cerr << "Error: Cannot read Di1 temperature from " << path << std::endl;
        return -1; // Error reading temperature
    }
    
    int raw_temp;
    if (!(temp_file >> raw_temp)) {
        std::cerr << "Error: Failed to parse temperature value" << std::endl;
        temp_file.close();
        return -1;
    }
    temp_file.close();
    
    // Convert from millidegrees to degrees Celsius (divide by 1000)
    // Ignoring the lower 3 digits as requested
    return raw_temp / 1000;
}

// Helper function to split text into multiple lines that fit within the given width
std::vector<std::string> split_text_to_lines(const std::string& text, VGfloat max_width, VGfloat font_size) {
    std::vector<std::string> lines;
    
    // Single space width for calculations
    VGfloat space_width = vgaux_textLength(&DejaVuSansMono, " ", font_size);
    
    // Split text into words
    std::vector<std::string> words;
    std::istringstream iss(text);
    std::string word;
    while (iss >> word) {
        words.push_back(word);
    }
    
    if (words.empty()) {
        lines.push_back("");
        return lines;
    }
    
    std::string current_line = words[0];
    VGfloat current_width = vgaux_textLength(&DejaVuSansMono, current_line.c_str(), font_size);
    
    for (size_t i = 1; i < words.size(); ++i) {
        const std::string& next_word = words[i];
        VGfloat word_width = vgaux_textLength(&DejaVuSansMono, next_word.c_str(), font_size);
        VGfloat new_width = current_width + space_width + word_width;
        
        if (new_width <= max_width) {
            // Word fits on current line
            current_line += " " + next_word;
            current_width = new_width;
        } else {
            // Start new line
            lines.push_back(current_line);
            current_line = next_word;
            current_width = word_width;
        }
    }
    
    // Add the last line
    if (!current_line.empty()) {
        lines.push_back(current_line);
    }
    
    return lines;
}

// Draw multiple lines of text, returns the number of lines drawn
size_t draw_multiline_text(const std::string& text, int x_pos, int y_pos, VGfloat max_width, 
                          VGfloat line_height, size_t max_lines, VGfloat font_size) {
    std::vector<std::string> lines = split_text_to_lines(text, max_width - x_pos, font_size);
    
    // Limit the number of lines to draw
    size_t lines_to_draw = std::min(lines.size(), max_lines);
    
    // Draw lines in reverse order so the last line appears at the bottom
    for (size_t i = 0; i < lines_to_draw; ++i) {
        // Draw from bottom to top: last line at y_pos, second-to-last at y_pos + line_height, etc.
        size_t line_index = lines_to_draw - 1 - i;  // Reverse index
        vgaux_drawText(&DejaVuSansMono, lines[line_index].c_str(), x_pos, y_pos + line_height * i, font_size);
    }
    
    return lines_to_draw;
}

// Draw result with history
int draw_result(const std::string& result, size_t history_size, bool store_result) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }

    static size_t _history_size = 0;

    if (_history_size == 0) {
        _history_size = history_size;
    }
    else if (_history_size != history_size) {
        std::cout << "Warning: Invalid output history size change. Keeping previous size of " << _history_size << std::endl;
    }

    static std::vector<std::string> history;

    if (store_result) {
        history.push_back(result);
        if (history.size() > _history_size) {
            history.erase(history.begin());
        }
    }

    // Scaling with font size
    const VGfloat font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;

    // Draw result text and history
    float line_height = font_size + 12;
    int x_pos = 4, y_pos = 10;
    vgaux_color(VGAUX_BLACK, VGAUX_WHITE, 0.5f, 1.0f);
    vgaux_drawFillRect(0, 0, _osd_fb_width, line_height * (history_size + 1) + y_pos);
    
    // Draw current result (allow up to 2 lines)
    size_t line_count = draw_multiline_text(result, x_pos, y_pos, _osd_fb_width, line_height, 2, font_size);

    // Draw history entries
    size_t history_count = 1;
    while ((history_count < (history.size() + 1)) && (line_count <= history_size)) {
        const std::string& history_entry = history[history.size() - history_count];
        
        // Check how many lines this history entry would need
        std::vector<std::string> history_lines = split_text_to_lines(history_entry, _osd_fb_width - x_pos, font_size);
        size_t needed_lines = history_lines.size();
        
        // Check if this history entry would fit in the remaining space
        if (line_count + needed_lines > history_size + 1) {
            // This history entry won't fit completely, skip it
            history_count++;
            continue;
        }
        
        // Draw this history entry
        vgaux_color(VGAUX_BLACK, VGAUX_WHITE, 0.5f, 0.1f * (9 - history_count));
        size_t history_lines_drawn = draw_multiline_text(history_entry, x_pos, y_pos + line_height * line_count, 
                                                        _osd_fb_width, line_height, 
                                                        history_size + 1 - line_count, font_size);
        line_count += history_lines_drawn;
        history_count++;
    }

    return 0;
}

// Width of a string in the font draw_text_lines() would use for it.
static float osd_text_width(const std::string& s, VGfloat font_size) {
    return _osd_ft_ready ? vgaux_ft_textLength(s.c_str(), font_size)
                         : vgaux_textLength(&NotoSansJP, s.c_str(), font_size);
}

std::vector<std::string> osd_wrap_text(const std::string& text) {
    std::vector<std::string> out;
    if (!_osd_initialized) {
        out.push_back(text);
        return out;
    }

    const VGfloat font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;
    // 4 is draw_text_lines()' left margin; leave the same on the right.
    const float max_width = (float)_osd_fb_width - 8.0f;

    std::string line;
    float width = 0.0f;
    for (size_t i = 0; i < text.size();) {
        const unsigned char b = (unsigned char)text[i];
        size_t len = 1;
        if ((b & 0xE0) == 0xC0)      len = 2;
        else if ((b & 0xF0) == 0xE0) len = 3;
        else if ((b & 0xF8) == 0xF0) len = 4;
        if (i + len > text.size()) len = text.size() - i;

        const std::string ch = text.substr(i, len);
        i += len;

        // Measured per character and summed rather than re-measuring the whole line: the
        // FreeType path loads a glyph per character, so re-measuring would be quadratic
        // and land on the token loop.
        const float w = osd_text_width(ch, font_size);
        if (!line.empty() && width + w > max_width) {
            out.push_back(line);
            line.clear();
            width = 0.0f;
        }
        line += ch;
        width += w;
    }
    out.push_back(line);
    return out;
}

// Draw a list of text lines with optional highlight
int draw_text_lines(const std::vector<std::string>& lines, int highlight_line) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        return -1;
    }
    if (lines.empty()) {
        return 0;
    }

    const VGfloat font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;
    float line_height = font_size + 4;
    int x_pos = 4, y_pos = 4;
    int total_height = (int)(line_height * lines.size()) + y_pos * 2;

    // OpenVG puts the origin at the bottom left, so the first line goes at the top of the
    // block and each following one a line lower - subtracting, not adding. Adding put the
    // list on screen upside down, with lines[0] at the bottom.
    const float top = _osd_fb_height - y_pos - line_height;

    // Background
    vgaux_color(VGAUX_BLACK, VGAUX_BLACK, 0.5f, 1.0f);
    vgaux_drawFillRect(0, _osd_fb_height - total_height, _osd_fb_width, total_height);

    for (size_t i = 0; i < lines.size(); ++i) {
        const float y = top - line_height * i;
        if ((int)i == highlight_line) {
            // Highlight bar
            vgaux_color(VGAUX_BLACK, VGAUX_GREEN, 0.6f, 1.0f);
            vgaux_drawFillRect(0, y, _osd_fb_width, line_height);
            vgaux_color(VGAUX_GREEN, VGAUX_GREEN, 1.0f, 1.0f);
        } else {
            vgaux_color(VGAUX_WHITE, VGAUX_WHITE, 1.0f, 1.0f);
        }
        // Three fonts, in order of how much they can draw. DejaVuSansMono has no CJK at
        // all, and dropped every Japanese character on the floor. The NotoSansJP that vgaux
        // embeds is a subset: it drew the kana and dropped the kanji, which reads worse
        // than nothing because the sentence looks complete. A real font through FreeType
        // covers everything, so it is used when one was loaded.
        if (_osd_ft_ready) {
            vgaux_ft_drawText(lines[i].c_str(), x_pos, y, font_size);
        } else {
            vgaux_drawText(&NotoSansJP, lines[i].c_str(), x_pos, y, font_size);
        }
    }

    return 0;
}

int draw_info(const std::vector<InfoData>& info_list, InfoPosition position, int y_position) {
    if (is_osd_disabled()) {
        return 0;
    }
    if (!_osd_initialized) {
        std::cerr << "Error: OSD not initialized. Call osd_initialize() first." << std::endl;
        return -1;
    }
    
    if (info_list.empty()) {
        return 0; // Nothing to display
    }

    // Static variable to remember the maximum integer width to keep label position fixed
    static int cached_max_integer_width = 0;

    // Scaling with font size
    const VGfloat font_size = (float)_osd_fb_width / DEFAULT_WIDTH * FONT_SIZE;
    const int padding = 4;
    
    // Find the maximum width for each component and analyze decimal positions
    int max_label_width = 0;
    int max_integer_width = 0;
    int max_decimal_width = 0;
    int max_unit_width = 0;
    
    std::vector<std::string> labels, integer_parts, decimal_parts, units;
    
    for (const auto& info : info_list) {
        // Format label
        std::string label = info.label;
        labels.push_back(label);
        if (!label.empty()) {
            int label_width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, label.c_str(), font_size));
            max_label_width = std::max(max_label_width, label_width);
        }
        
        // Format value with specified precision and split into integer/decimal parts
        std::ostringstream value_oss;
        if (info.precision == 0) {
            // For precision 0, format as integer to avoid decimal point
            value_oss << static_cast<int>(info.value);
        } else {
            value_oss << std::fixed << std::setprecision(info.precision) << info.value;
        }
        std::string value_str = value_oss.str();
        
        // Split value into integer and decimal parts
        std::string integer_part, decimal_part;
        if (info.precision == 0) {
            // For precision 0, treat entire value as integer part
            integer_part = value_str;
            decimal_part = "";
        } else {
            size_t dot_pos = value_str.find('.');
            if (dot_pos != std::string::npos) {
                integer_part = value_str.substr(0, dot_pos);
                decimal_part = value_str.substr(dot_pos); // includes the '.'
            } else {
                integer_part = value_str;
                decimal_part = "";
            }
        }
        
        integer_parts.push_back(integer_part);
        decimal_parts.push_back(decimal_part);
        
        // Calculate widths
        int integer_width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, integer_part.c_str(), font_size));
        max_integer_width = std::max(max_integer_width, integer_width);
        
        if (!decimal_part.empty()) {
            int decimal_width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, decimal_part.c_str(), font_size));
            max_decimal_width = std::max(max_decimal_width, decimal_width);
        }
        
        // Format unit
        std::string unit = info.unit;
        units.push_back(unit);
        if (!unit.empty()) {
            int unit_width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, unit.c_str(), font_size));
            max_unit_width = std::max(max_unit_width, unit_width);
        }
    }
    
    // Update cached max integer width if current is larger
    if (max_integer_width > cached_max_integer_width) {
        cached_max_integer_width = max_integer_width;
    }
    // Use cached value to keep label position fixed
    max_integer_width = cached_max_integer_width;
    
    // Calculate character width for space padding
    int space_width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, " ", font_size));
    if (space_width <= 0) space_width = 1; // Fallback
    
    // Format all strings with precise alignment
    std::vector<std::string> formatted_strings;
    int max_total_width = 0;
    
    for (size_t i = 0; i < info_list.size(); ++i) {
        std::ostringstream oss;
        
        // Left-align labels using character-based alignment
        if (max_label_width > 0) {
            int max_label_chars = (max_label_width + space_width - 1) / space_width;
            if (!labels[i].empty()) {
                // Left-align: label first, then trailing spaces, then separator space
                int current_label_chars = labels[i].length();
                int trailing_spaces = max_label_chars - current_label_chars;
                oss << labels[i] << std::string(std::max(0, trailing_spaces), ' ') << " ";
            } else {
                // Empty label: add spaces equivalent to max label character width + separator
                oss << std::string(max_label_chars + 1, ' ');
            }
        }
        
        // Right-align integer part using character-based calculation
        int max_integer_chars = (max_integer_width + space_width - 1) / space_width;
        int current_integer_chars = integer_parts[i].length();
        int integer_spaces = std::max(0, max_integer_chars - current_integer_chars);
        oss << std::string(integer_spaces, ' ') << integer_parts[i];
        
        // Add decimal part (left-aligned after decimal point)
        if (!decimal_parts[i].empty()) {
            oss << decimal_parts[i];
            
            // Pad decimal part to consistent width using character-based calculation
            int max_decimal_chars = (max_decimal_width + space_width - 1) / space_width;
            int current_decimal_chars = decimal_parts[i].length();
            int decimal_spaces = std::max(0, max_decimal_chars - current_decimal_chars);
            oss << std::string(decimal_spaces, ' ');
        } else if (max_decimal_width > 0) {
            // No decimal part but others have it - add equivalent spacing
            int max_decimal_chars = (max_decimal_width + space_width - 1) / space_width;
            oss << std::string(max_decimal_chars, ' ');
        }
        
        // Add fixed spacing before unit to align all units to the same position
        oss << " ";
        
        // Add unit at fixed position (left-aligned at this position)
        if (!units[i].empty()) {
            oss << units[i];
            
            // Pad unit using character-based calculation for consistent total width
            int max_unit_chars = (max_unit_width + space_width - 1) / space_width;
            int current_unit_chars = units[i].length();
            int unit_spaces = std::max(0, max_unit_chars - current_unit_chars);
            oss << std::string(unit_spaces, ' ');
        } else {
            // No unit: add spaces equivalent to max unit character width
            int max_unit_chars = (max_unit_width + space_width - 1) / space_width;
            oss << std::string(max_unit_chars, ' ');
        }
        
        formatted_strings.push_back(oss.str());
    }
    
    // Calculate the maximum total width across all formatted strings
    max_total_width = 0;  // Reset the existing variable
    for (const auto& str : formatted_strings) {
        int width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, str.c_str(), font_size));
        max_total_width = std::max(max_total_width, width);
    }
    
    // Find the maximum character length for consistent padding
    size_t max_char_length = 0;
    for (const auto& str : formatted_strings) {
        max_char_length = std::max(max_char_length, str.length());
    }
    
    // Pad all strings to the same character length
    for (size_t i = 0; i < formatted_strings.size(); ++i) {
        size_t current_length = formatted_strings[i].length();
        if (current_length < max_char_length) {
            size_t needed_chars = max_char_length - current_length;
            formatted_strings[i] += std::string(needed_chars, ' ');
        }
    }
    
    // Recalculate max_total_width after padding
    max_total_width = 0;
    for (const auto& str : formatted_strings) {
        int width = static_cast<int>(vgaux_textLength(&DejaVuSansMono, str.c_str(), font_size));
        max_total_width = std::max(max_total_width, width);
    }
    
    // Calculate dimensions
    const int line_height = static_cast<int>(font_size + 2);
    const int total_height = static_cast<int>(info_list.size() * line_height + padding * 2);
    const int total_width = max_total_width + padding * 2;
    
    // Calculate position
    int rect_x, rect_y;
    if (position == InfoPosition::RIGHT) {
        rect_x = _osd_fb_width - total_width;
    } else {
        rect_x = 0;
    }
    rect_y = y_position;
    
    // Ensure the rectangle fits within screen bounds
    if (rect_y + total_height > _osd_fb_height) {
        rect_y = _osd_fb_height - total_height;
    }
    if (rect_y < 0) {
        rect_y = 0;
    }
    
    // Draw background rectangle
    vgaux_color(VGAUX_BLACK, VGAUX_WHITE, 0.7f, 1.0f);
    vgaux_drawFillRect(rect_x, rect_y, total_width, total_height);
    
    // Draw each text line in reverse order (last item in vector at top)
    for (size_t i = 0; i < formatted_strings.size(); ++i) {
        int text_x = rect_x + padding;
        // Reverse order: last item (i = size-1) at top (y = 0), first item (i = 0) at bottom
        size_t display_index = formatted_strings.size() - 1 - i;
        int text_y = rect_y + padding + static_cast<int>(i * line_height);
        // Set per-line color if specified
        if (info_list[display_index].color >= 0) {
            vgaux_color(VGAUX_WHITE, static_cast<VGAUX_COLOR>(info_list[display_index].color), 0.0f, 1.0f);
        } else {
            vgaux_color(VGAUX_WHITE, VGAUX_WHITE, 0.0f, 1.0f);
        }
        vgaux_drawText(&DejaVuSansMono, formatted_strings[display_index].c_str(), text_x, text_y, font_size);
    }

    return 0;
}


std::vector<std::string> get_image_files(const std::string& folder) {
    std::vector<std::string> files;
    DIR* dir = opendir(folder.c_str());
    if (!dir) return files;

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;

        std::string path = folder + name;
        struct stat st;
        if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            std::string ext;
            size_t dot = name.find_last_of('.');
            if (dot != std::string::npos) {
                ext = name.substr(dot);
                std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
                if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".bmp") {
                    files.push_back(path);
                }
            }
        }
    }
    closedir(dir);
    std::sort(files.begin(), files.end());
    return files;
}

float calculate_iou(const BoundingBox& box1, const BoundingBox& box2, int det_type) {
    // Convert center coordinates to corner coordinates
	float box1_w;
	float box1_h;
	float box2_w;
	float box2_h;
    if (det_type == DetectionType2Corners) {
        box1_w = box1.two_corners.x2 - box1.two_corners.x1;
        box1_h = box1.two_corners.y2 - box1.two_corners.y1;
        box2_w = box2.two_corners.x2 - box2.two_corners.x1;
        box2_h = box2.two_corners.y2 - box2.two_corners.y1;
    } else{
        box1_w = box1.one_point_size.w;
        box1_h = box1.one_point_size.h;
        box2_w = box2.one_point_size.w;
        box2_h = box2.one_point_size.h;
    }
	float box1_x;
	float box1_y;
	float box2_x;
	float box2_y;
    if (det_type == DetectionType2Corners) {
        box1_x = box1.two_corners.x1;
        box1_y = box1.two_corners.y1;
        box2_x = box2.two_corners.x1;
        box2_y = box2.two_corners.y1;
    } else if (det_type == DetectionTypeTopLeftCornerSize) {
        // Already top-left -- unlike CenterSize, no half-size offset.
        box1_x = box1.top_left.x;
        box1_y = box1.top_left.y;
        box2_x = box2.top_left.x;
        box2_y = box2.top_left.y;
    } else {
        box1_x = box1.one_point_size.x - box1.one_point_size.w / 2.f;
        box1_y = box1.one_point_size.y - box1.one_point_size.h / 2.f;
        box2_x = box2.one_point_size.x - box2.one_point_size.w / 2.f;
        box2_y = box2.one_point_size.y - box2.one_point_size.h / 2.f;
    }

    float IOU = 0.f;

	float endx, startx, width, area1, area2, area;
	float endy, starty, height;

	endx   = std::max(box1_x + box1_w, box2_x + box2_w);
	startx = std::min(box1_x, box2_x);
	width  = box1_w + box2_w - (endx - startx);

	endy   = std::max(box1_y + box1_h, box2_y + box2_h);
	starty = std::min(box1_y, box2_y);
	height = box1_h + box2_h - (endy - starty);

	if ( width > 0.f && height > 0.f ) {
		area1 = box1_w * box1_h;
		area2 = box2_w * box2_h;
		area  = width * height;
		IOU   = (area) / (area1 + area2 - area);
	}

	return IOU;
}

void apply_nms(std::vector<BoundingBox>& boxes, float iou_threshold, int det_type, int max_boxes) {
    if (boxes.size() <= 1) {
        return;
    }

    std::sort(boxes.begin(), boxes.end(), [](const BoundingBox& a, const BoundingBox& b){return a.score > b.score;});
    const size_t n = boxes.size();
    std::vector<char> removed(n, 0);
    std::vector<BoundingBox> kept;
    kept.reserve(std::min((size_t)max_boxes, n));
    for (size_t i = 0; i < n; ++i) {
        if (removed[i]) continue;
        const BoundingBox& bi = boxes[i];
        kept.push_back(bi);
        if ((int)kept.size() >= max_boxes) break;
        for (size_t j = i + 1; j < n; ++j) {
            if (removed[j]) continue;
            if (boxes[j].label != bi.label) continue;
            float iou = calculate_iou(bi, boxes[j], det_type);
            if (iou > iou_threshold) {
                removed[j] = 1;
            }
        }
    }
    boxes = std::move(kept);
}
