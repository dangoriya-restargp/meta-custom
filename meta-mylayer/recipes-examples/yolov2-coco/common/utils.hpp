/* Copyright (c) 2025 Digital Media Professionals Inc. All rights reserved. */
#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <chrono>
#include <algorithm>
#include "model_types.hpp"
#include "parser_utils.hpp"
#include "cv_image.h"
#include "drawing_utils.hpp"
#include "drm_plane.h"

struct CameraInfo {
    std::string device_path;
    std::string name;
    std::string driver;
    int priority;  // Lower number = higher priority
};

// Information display data structure
struct InfoData {
    std::string label;      // Display label (e.g., "inference")
    float value;          // Numeric value (e.g., 10.0)
    std::string unit;      // Unit string (e.g., "ms", "fps", "°C")
    int precision;        // Decimal places for value display (default: 1)
    int color;            // Text color (VGAUX_COLOR enum value, -1 = default white)
    
    InfoData(const std::string& l, double v, const std::string& u, int p = 1, int c = -1) 
        : label(l), value(v), unit(u), precision(p), color(c) {}
};

// Position enumeration for info display
enum class InfoPosition {
    LEFT,   // Display on the left side
    RIGHT   // Display on the right side
};

// Memory usage information structure
struct MemoryInfo {
    long general_mb;    // General memory usage in MB (VmRSS)
    long cma_mb;        // CMA memory usage in MB (app-specific)
    
    MemoryInfo() : general_mb(0), cma_mb(0) {}
};

enum class ScalingMode {
    FIT_WITHIN,         // Letterboxing, add black bars
    STRETCH_TO_FIT,     // Different scale factors for width/height
    CROP_TO_FIT         // Scale to fill, crop excess
};

// Where draw_output_bbox() places each box's label relative to the box.
enum class LabelPosition {
    TOP,
    BOTTOM,
    LEFT,
    RIGHT,
    AUTO    // Automatically choose based on box position and screen edges
};

std::string get_current_time_str();
std::vector<CameraInfo> detect_available_cameras();
std::string select_best_camera();
bool is_icatch_camera(const std::string& camera_path);
int format_to_video_format(uint32_t format, di1media::VIDEO_FMT* video_format);
bool is_osd_disabled();
int osd_initialize(int osd_fb_width, int osd_fb_height);

/**
 * @brief Records the primary (video) plane's actual buffer size, so that
 * original-image-space -> OSD-space drawing coordinates can be routed through
 * primary-plane space instead of assuming the OSD plane shares its aspect
 * ratio.
 */
void set_primary_framebuffer_size(int width, int height);
void osd_clear();
void osd_draw_background();
void deinit_osd();
int show_osd();

/**
 * @brief Atomically commit the requested DRM planes (primary video and/or OSD+alpha) to the screen.
 * @param flg_primary Bind and commit `frame_buffer` as the primary plane.
 * @param flg_osd Bind and commit the OSD/alpha planes (no-op if OSD isn't initialized).
 * @param frame_buffer Primary plane to bind; required when flg_primary is set.
 */
int commit_planes(bool flg_primary, bool flg_osd, DrmPlaneSurface* frame_buffer = nullptr);
int draw_output_classification(const std::string& predicted_label);
void scale_bbox(const TopLeftCorner &input_box, TopLeftCorner &output_box, int input_width, int input_height, int output_width, int output_height, ScalingMode scalingMode, bool revert_transform);
void convert_bbox_format(const BoundingBox& input_box, BoundingBox& output_box, DetectionType target_type);
/** @brief Maps a box from original-captured-frame space into OSD screen pixel space (not Y-flipped - caller applies OpenVG's bottom-left-origin flip). */
void scale_original_to_screen(const TopLeftCorner &original, TopLeftCorner &screen, int original_width, int original_height);

/** @brief 4 image-space corners of `box` honoring box.angle_rad, TL/TR/BR/BL order. */
void get_bbox_corners(const BoundingBox& box, float corners_x[4], float corners_y[4]);

/**
 * @brief Corners of a "vertical slice" of `box`'s own quad between local-width
 * fractions [t0, t1] (0 = TL/BL edge, 1 = TR/BR edge). TL/TR/BR/BL order.
 * Reduces to an axis-aligned sub-rect when box.angle_rad == 0.
 */
void get_bbox_sub_quad(const BoundingBox& box, float t0, float t1, float sub_x[4], float sub_y[4]);

/**
 * @brief Draw one annotated box: stroke rect + optional label
 * 
 * Caller sets stroke color/line width beforehand (via vgaux_color()/vgaux_lineWidth() directly) 
 *
 * @param label_position LabelPosition::AUTO tries to place the label in a position that doesn't overlap the box or go off-screen.
 * @param label_font_size Label font size in OSD pixels; <= 0 (default) keeps the auto-computed size ((_osd_fb_width / DEFAULT_WIDTH) * FONT_SIZE).
 */
int draw_bbox(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const BoundingBox& box, const std::string& label = "", LabelPosition label_position = LabelPosition::AUTO, float label_font_size = -1.0f);

/**
 * @brief Filled box with `text` sized to fit inside it (single line).
 * Caller sets fill/text color via vgaux_color() beforehand.
 */
int draw_text_overlay(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const BoundingBox& box, const std::string& text);

/**
 * @brief Batch convenience wrapper: draws every box in `boxes` via
 * draw_bbox(), with each label built from fixed_label (or the COCO class
 * name) plus an automatic " NN%" score suffix.
 */
int draw_output_bbox(int nn_input_width, int nn_input_height, int original_width, int original_height, ScalingMode scaling_mode, const std::vector<BoundingBox>& boxes, std::string input_mode, const std::string& fixed_label = "", LabelPosition label_position = LabelPosition::TOP, float label_font_size = -1.0f);
/**
 * @brief Draw a thin solid red bar between two original-space points (x0,y0)-(x1,y1).
 * Works for both axis-aligned (x0==x1) and rotated split markers.
 */
int draw_vbar(float x0, float y0, float x1, float y1, int original_width, int original_height, float bar_width_px = 3.0f);
int draw_landmarks(int nn_input_width, int nn_input_height, int original_width, int original_height, const std::vector<FaceFeatures>& faceFeaturesList, drawing_utils::DrawModeBase & draw_params);
int draw_result(const std::string& result, size_t history_size, bool store_result);
int draw_text_lines(const std::vector<std::string>& lines, int highlight_line = -1);
/**
 * @brief Break one string into lines that fit the OSD width, a codepoint at a time.
 * split_text_to_lines() cannot do this for Japanese: it breaks on spaces, and there
 * are none, so a sentence just ran off the right edge of the plane.
 */
std::vector<std::string> osd_wrap_text(const std::string& text);
int draw_title(const std::string& title);
int draw_info(const std::vector<InfoData>& info_list, InfoPosition position, int y_position);
void init_memory_baseline();
MemoryInfo get_memory_usage();
std::vector<std::string> get_image_files(const std::string& folder);
float calculate_iou(const BoundingBox& box1, const BoundingBox& box2, int det_type);
void apply_nms(std::vector<BoundingBox>& boxes, float iou_threshold, int det_type, int max_boxes);

// Temperature API
int get_di1_temperature();

/**
 * @brief Dumps the OSD, alpha, and primary plane into a single RGB888 file.
 *
 * Call before commit_planes() while the draw buffers are still current.
 *
 * @param path Output file path.
 * @param primary_frame Primary plane (DrmPlaneSurface*), required; VIDEO_FMT_ICA1 image format
 * should be used to avoid format conversion errors.
 * @param format Output file format: ImageDumpFormat::JPEG (default) or ImageDumpFormat::RAW_RGB.
 * @param quality DumpQuality::HIGH (default, CPU, slow; avoids iCatCvMerge's own alpha-blend
 * precision limits) or LOW (hardware, fast).
 * @return 0 on success, negative on error.
 */
int osd_dump(std::string& path, const DrmPlaneSurface* primary_frame = nullptr, ImageDumpFormat format = ImageDumpFormat::JPEG, DumpQuality quality = DumpQuality::HIGH);
