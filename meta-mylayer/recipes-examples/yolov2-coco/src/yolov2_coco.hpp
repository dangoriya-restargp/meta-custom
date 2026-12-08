/*
 * YOLOv2-COCO Object Detection Application
 *
 * Based on ONNX Model Zoo YOLOv2-COCO:
 * https://github.com/onnx/models/tree/main/validated/vision/object_detection_segmentation/yolov2-coco
 *
 * Model Specifications:
 *   Input:  image [1, 3, 416, 416] (NCHW format, RGB)
 *   Output: [1, 125, 13, 13] where 125 = 5 anchors x (5 coords + 20 classes)
 *           5 coords = x, y, w, h, objectness
 *           20 classes = COCO classes (person, bicycle, car, ...)
 *
 * Architecture:
 *   - Single input tensor
 *   - Single output tensor (no scale_factor needed)
 *   - 5 anchor boxes per grid cell
 *   - 13x13 grid = 169 cells
 *   - Total predictions: 169 x 5 = 845 boxes
 *
 * This is a simplified, beginner-friendly implementation for A3000 hardware.
 */

#ifndef YOLOV2_COCO_HPP
#define YOLOV2_COCO_HPP

#include "inference_common.hpp"
#include <vector>
#include <memory>
#include <chrono>
#include <string>
#include <cmath>
#include "a3000_inferencer.h"
#include "yolov2_coco_config.hpp"

// COCO 20 class names (YOLOv2-COCO uses 20 classes, not 80)
static const std::vector<std::string> COCO_CLASSES_20 = {
    "aeroplane", "bicycle", "bird", "boat", "bottle",
    "bus", "car", "cat", "chair", "cow",
    "diningtable", "dog", "horse", "motorbike", "person",
    "pottedplant", "sheep", "sofa", "train", "tvmonitor"
};

// YOLOv2-COCO anchor boxes (width, height) - from original model
static const std::vector<std::pair<float, float>> YOLOV2_ANCHORS = {
    {1.3221f, 1.73145f},   // anchor 0
    {3.19275f, 4.00944f},  // anchor 1
    {5.05587f, 8.09892f},  // anchor 2
    {9.47112f, 4.84053f},  // anchor 3
    {11.2364f, 10.0071f}   // anchor 4
};

/**
 * @struct YoloBox
 * @brief Represents a decoded YOLOv2 bounding box before NMS
 */
struct YoloBox {
    float x1, y1, x2, y2;  // Corners in model input coordinates (416x416)
    float confidence;       // Objectness * class probability
    int class_id;           // Best class index (0-19)
};

/**
 * @struct Yolov2SpeBuffer
 * @brief YOLOv2-COCO specific per-slot buffer data
 * 
 * YOLOv2 has single input and single output, simpler than PP-YOLOE.
 * Each buffer slot holds input/output memory for each session (model).
 */
struct Yolov2SpeBuffer : public BufferSlot {
    std::vector<YoloBox> decoded_boxes;  // Decoded boxes before NMS
    std::vector<BoundingBox> final_boxes; // Final boxes after NMS (for drawing)
    
    // Per-session memory (for multi-model support)
    std::vector<std::vector<di1media::Memory>> input_data;        // [session][in_node]
    std::vector<std::vector<a3000_mem>>        in_external_mem;    // [session][in_node]
    std::vector<std::vector<di1media::Memory>> output_data;       // [session][out_node]
    std::vector<std::vector<a3000_mem>>        out_external_mem;   // [session][out_node]
};

/**
 * @class Yolov2CocoPipeline
 * @brief Main inference pipeline for YOLOv2-COCO
 * 
 * Flow:
 *   1. preprocess()   - Camera frame -> normalized tensor (RGB, /255)
 *   2. run_inference() - Run on A3000 NPU
 *   3. postprocess()  - Decode output -> NMS -> draw boxes on OSD
 */
class Yolov2CocoPipeline : public InferencePipeline<Yolov2SpeBuffer, Yolov2CocoConfig> {
public:
    explicit Yolov2CocoPipeline(const Yolov2CocoConfig& config);
    ~Yolov2CocoPipeline() override;

protected:
    // Main pipeline stages (pure virtual in base)
    bool preprocess(BufferSlot& buf) override;
    bool run_inference(BufferSlot& buf) override;
    bool postprocess(BufferSlot& buf, float fps) override;

private:
    // ============================================================
    // Configuration (copied from config for easy access)
    // ============================================================
    float confidence_threshold_;    // Minimum confidence to keep a detection
    float nms_iou_threshold_;       // IoU threshold for Non-Maximum Suppression
    int max_detections_;            // Maximum number of detections to keep
    
    // Multi-model session management
    std::vector<std::unique_ptr<a3000::a3000_inferencer>> inferencers_;
    size_t current_session_idx_ = 0;
    float session_switch_interval_sec_;
    std::chrono::steady_clock::time_point last_session_switch_time_;
    std::string current_model_name_;
    std::vector<std::string> model_names_;

    // Model I/O info (per session)
    std::vector<std::vector<a3000::a3000_node_info>> session_input_info_;
    std::vector<std::vector<a3000::a3000_node_info>> session_output_info_;
    std::vector<a3000::a3000_node_info> input_info_;   // Copy from session 0
    std::vector<a3000::a3000_node_info> output_info_;  // Copy from session 0

    // Model dimensions (from input tensor shape)
    int channels_ = 3;
    int height_ = 416;
    int width_ = 416;
    int input_bytes_ = 0;

    // Output tensor dimensions (from output tensor shape)
    int grid_h_ = 13;
    int grid_w_ = 13;
    int num_anchors_ = 5;
    int num_classes_ = 20;
    int output_channels_ = 125;  // 5 * (5 + 20) = 125

    // Normalization lookup tables (RGB planar, /255)
    di1media::Memory norm_table_[3];

    // Performance tracking
    double dram_MBps_ = 0.0;
    double dram_MBpf_ = 0.0;
    std::chrono::steady_clock::time_point last_dram_sample_time_{};
    bool dram_sample_initialized_ = false;
    int cma_mb_ = 0;
    int temperature_ = 0;

    // Per-model performance tracking
    std::vector<float>  per_model_inference_ms_;
    std::vector<double> per_model_dram_MBps_;
    std::vector<double> per_model_dram_MBpf_;

    // Display configuration
    InfoDisplayConfig info_display_config_;

    // ============================================================
    // Helper methods
    // ============================================================
    
    // Switch to next model if interval elapsed (for multi-model comparison)
    void update_session_if_needed();
    
    // Get current active inferencer
    a3000::a3000_inferencer* get_current_inferencer();

    // Decode raw YOLOv2 output tensor to bounding boxes
    void decode_output(const __fp16* output, std::vector<YoloBox>& boxes);

    // Apply Non-Maximum Suppression
    void apply_nms(std::vector<YoloBox>& boxes, std::vector<BoundingBox>& output);

    // Sigmoid function for objectness and class probabilities
    inline float sigmoid(float x) { return 1.0f / (1.0f + expf(-x)); }
};

#endif // YOLOV2_COCO_HPP