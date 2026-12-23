#pragma once

#include "a3000_inferencer.h"
#include "cv_mem.h"
#include "cv_image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace yolo_uat {

/**
 * One detected object in model-input coordinates (416x416).
 *
 * The camera/display code converts these coordinates to the screen.
 */
struct Detection {
    float x1;
    float y1;
    float x2;
    float y2;
    float confidence;
    int class_id;
};

/**
 * Minimal YOLOv2-COCO inference wrapper for the A3000 NPU.
 *
 * It uses:
 * - one fixed-shape model input;
 * - one [1, 425, 13, 13] FP16 output tensor for the official 80-class model;
 * - five YOLOv2 anchors;
 * - 80 COCO classes.
 *
 * Caller-owned CMA memory is registered with the inferencer through external
 * memory handles. The camera frame is preprocessed by Di1Media hardware APIs.
 */
class YoloDetector {
public:
    YoloDetector(const std::string& model_path,
                 float confidence_threshold = 0.25f,
                 float nms_iou_threshold = 0.45f,
                 int max_detections = 100);
    ~YoloDetector();

    YoloDetector(const YoloDetector&) = delete;
    YoloDetector& operator=(const YoloDetector&) = delete;

    bool is_ready() const { return ready_; }

    /**
     * Preprocess an ICA1 camera frame, run inference, and return detections.
     * Detections use model-input coordinates in the range [0, model_size].
     */
    bool detect(const di1media::Image& camera_frame,
                std::vector<Detection>& detections);

    const char* last_error() const { return last_error_.c_str(); }
    int model_width() const { return model_width_; }
    int model_height() const { return model_height_; }
    int num_classes() const { return num_classes_; }
    const char* class_name(int class_id) const;

private:
    bool initialize();
    bool prepare_normalization_table();
    void decode_output(const __fp16* output,
                       std::vector<Detection>& detections);
    void apply_nms(std::vector<Detection>& detections);
    float sigmoid(float value) const;

    std::string model_path_;
    float confidence_threshold_;
    float nms_iou_threshold_;
    int max_detections_;

    bool ready_ = false;
    std::string last_error_;

    a3000::a3000_inferencer* inferencer_ = nullptr;
    std::vector<a3000::a3000_node_info> input_nodes_;
    std::vector<a3000::a3000_node_info> output_nodes_;

    di1media::Memory input_memory_;
    di1media::Memory output_memory_;
    di1media::Memory normalization_table_[3] = {};
    a3000_mem input_external_memory_ = nullptr;
    a3000_mem output_external_memory_ = nullptr;

    int model_width_ = 416;
    int model_height_ = 416;
    int grid_width_ = 13;
    int grid_height_ = 13;
    int num_anchors_ = 5;
    int num_classes_ = 20;
};

} // namespace yolo_uat
