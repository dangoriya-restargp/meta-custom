/*
 * Small YOLOv2-COCO inference wrapper for the A3000 NPU.
 *
 * This file intentionally does not depend on the camera or DRM display.
 * It receives an ICA1 image, runs the model, and returns normalized
 * detections. That separation makes the inference stages easy to reuse.
 */

#include "yolo_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <utility>

namespace yolo_uat {

namespace {

const char* kCocoClasses20[] = {
    "aeroplane", "bicycle", "bird", "boat", "bottle",
    "bus", "car", "cat", "chair", "cow",
    "diningtable", "dog", "horse", "motorbike", "person",
    "pottedplant", "sheep", "sofa", "train", "tvmonitor"
};

// Original YOLOv2-COCO anchors, expressed in grid-cell units.
const std::pair<float, float> kAnchors[] = {
    {1.3221f, 1.73145f},
    {3.19275f, 4.00944f},
    {5.05587f, 8.09892f},
    {9.47112f, 4.84053f},
    {11.2364f, 10.0071f}
};

} // namespace

YoloDetector::YoloDetector(const std::string& model_path,
                           float confidence_threshold,
                           float nms_iou_threshold,
                           int max_detections)
    : model_path_(model_path),
      confidence_threshold_(confidence_threshold),
      nms_iou_threshold_(nms_iou_threshold),
      max_detections_(max_detections) {
    ready_ = initialize();
}

YoloDetector::~YoloDetector() {
    if (inferencer_) {
        if (input_external_memory_ && !input_nodes_.empty()) {
            inferencer_->unregister_external_memory(&input_nodes_[0], input_external_memory_);
            input_external_memory_ = nullptr;
        }
        if (output_external_memory_ && !output_nodes_.empty()) {
            inferencer_->unregister_external_memory(&output_nodes_[0], output_external_memory_);
            output_external_memory_ = nullptr;
        }

        inferencer_->finalize();
        delete inferencer_;
        inferencer_ = nullptr;
    }

    di1media::free_normalize_lookup_table(normalization_table_);
}

bool YoloDetector::initialize() {
    if (!a3000::a3000_inferencer::initialize()) {
        last_error_ = "Failed to initialize the A3000 inferencer";
        return false;
    }

    inferencer_ = new (std::nothrow) a3000::a3000_inferencer();
    if (!inferencer_) {
        last_error_ = "Failed to allocate the A3000 inferencer";
        return false;
    }

    if (!inferencer_->inference_session(model_path_.c_str())) {
        last_error_ = inferencer_->get_last_error_message();
        if (last_error_.empty()) {
            last_error_ = "Failed to load model binary";
        }
        return false;
    }

    input_nodes_ = inferencer_->get_input_info();
    output_nodes_ = inferencer_->get_output_info();
    if (input_nodes_.empty() || output_nodes_.empty()) {
        last_error_ = "Model returned no input or output node";
        return false;
    }

    if (input_nodes_[0].shapes().size() < 4) {
        last_error_ = "Model input is not an NCHW tensor";
        return false;
    }

    const std::vector<uint32_t>& input_shape = input_nodes_[0].shapes();
    if (input_shape[1] != 3) {
        last_error_ = "YOLOv2 requires a 3-channel RGB input";
        return false;
    }
    model_height_ = static_cast<int>(input_shape[2]);
    model_width_ = static_cast<int>(input_shape[3]);

    if (output_nodes_[0].type() != A3000_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
        last_error_ = "YOLOv2-Coco output must use FLOAT16";
        return false;
    }

    const std::vector<uint32_t>& output_shape = output_nodes_[0].shapes();
    if (output_shape.size() < 4) {
        last_error_ = "Model output is not a 4-D tensor";
        return false;
    }

    // Standard YOLOv2-COCO layout: [batch, 125, 13, 13].
    const int output_channels = static_cast<int>(output_shape[1]);
    grid_height_ = static_cast<int>(output_shape[2]);
    grid_width_ = static_cast<int>(output_shape[3]);

    num_anchors_ = 5;
    num_classes_ = output_channels / num_anchors_ - 5;
    if (num_classes_ != 20 || output_channels != num_anchors_ * (5 + num_classes_)) {
        last_error_ = "Unsupported output shape; expected 125 channels (20 COCO classes)";
        return false;
    }

    if (!prepare_normalization_table()) {
        last_error_ = "Failed to prepare the RGB normalization table";
        return false;
    }

    // Allocate one caller-owned CMA input buffer and one caller-owned CMA output buffer.
    input_memory_.alloc(static_cast<uint32_t>(input_nodes_[0].bytes()));
    output_memory_.alloc(static_cast<uint32_t>(output_nodes_[0].bytes()));
    if (!input_memory_.pa || !input_memory_.va ||
        !output_memory_.pa || !output_memory_.va) {
        last_error_ = "Failed to allocate model input/output CMA memory";
        return false;
    }

    input_external_memory_ = inferencer_->register_external_memory(
        &input_nodes_[0],
        input_memory_.va,
        input_memory_.pa,
        input_memory_.size);
    output_external_memory_ = inferencer_->register_external_memory(
        &output_nodes_[0],
        output_memory_.va,
        output_memory_.pa,
        output_memory_.size);

    if (!input_external_memory_ || !output_external_memory_) {
        last_error_ = inferencer_->get_last_error_message();
        if (last_error_.empty()) {
            last_error_ = "Failed to register model external memory";
        }
        return false;
    }

    if (!input_nodes_[0].switch_mem(input_external_memory_) ||
        !output_nodes_[0].switch_mem(output_external_memory_)) {
        last_error_ = "Failed to switch model nodes to external CMA memory";
        return false;
    }

    ready_ = true;
    return true;
}

bool YoloDetector::prepare_normalization_table() {
    // YOLOv2 uses RGB values normalized as: (pixel - 0) / 255.
    // This LUT is converted to FP16 and used by the Di1Media preprocessor.
    static uint16_t lut_storage[3][256] = {};
    const uint16_t* lut[3] = {lut_storage[0], lut_storage[1], lut_storage[2]};

    for (int channel = 0; channel < 3; ++channel) {
        for (int value = 0; value < 256; ++value) {
            __fp16 normalized = static_cast<__fp16>(value / 255.0f);
            std::memcpy(&lut_storage[channel][value], &normalized, sizeof(uint16_t));
        }
    }

    return di1media::prepare_normalize_lookup_table(
        normalization_table_, lut) == 0;
}

bool YoloDetector::detect(const di1media::Image& camera_frame,
                          std::vector<Detection>& detections) {
    detections.clear();
    if (!ready_) {
        last_error_ = "YOLOv2 detector is not ready";
        return false;
    }

    // Destination is the model input tensor in RGB planar FP16 layout.
    di1media::Image model_input(
        model_width_, model_height_,
        input_memory_.pa,
        input_memory_.va,
        di1media::VIDEO_FMT_RGB888_PLANE,
        input_memory_.size);

    // Resize with letterboxing and normalize to /255.
    if (di1media::image_preproc(
            &model_input, &camera_frame, true, normalization_table_) < 0) {
        last_error_ = "Failed to preprocess camera frame for YOLOv2";
        return false;
    }

    if (!inferencer_->run(input_nodes_, output_nodes_)) {
        last_error_ = inferencer_->get_last_error_message();
        if (last_error_.empty()) {
            last_error_ = "A3000 inference run failed";
        }
        return false;
    }

    if (output_nodes_[0].type() != A3000_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
        last_error_ = "Inference output is not FP16";
        return false;
    }

    const __fp16* output = reinterpret_cast<const __fp16*>(output_memory_.va);
    decode_output(output, detections);
    apply_nms(detections);
    return true;
}

float YoloDetector::sigmoid(float value) const {
    return 1.0f / (1.0f + std::exp(-value));
}

void YoloDetector::decode_output(const __fp16* output,
                                 std::vector<Detection>& detections) {
    detections.clear();

    // Layout: [batch, channels, grid_height, grid_width].
    // 25 channels per anchor: tx, ty, tw, th, objectness, 20 classes.
    const int channels_per_anchor = 5 + num_classes_;
    const int stride_height = grid_width_;
    const int stride_channel = grid_height_ * grid_width_;

    for (int grid_y = 0; grid_y < grid_height_; ++grid_y) {
        for (int grid_x = 0; grid_x < grid_width_; ++grid_x) {
            for (int anchor = 0; anchor < num_anchors_; ++anchor) {
                const int base = anchor * channels_per_anchor * stride_channel
                               + grid_y * stride_height + grid_x;

                const float tx = static_cast<float>(output[base]);
                const float ty = static_cast<float>(output[base + stride_channel]);
                const float tw = static_cast<float>(output[base + 2 * stride_channel]);
                const float th = static_cast<float>(output[base + 3 * stride_channel]);
                const float objectness =
                    sigmoid(static_cast<float>(output[base + 4 * stride_channel]));

                float best_class_score = 0.0f;
                int best_class_id = -1;
                for (int class_id = 0; class_id < num_classes_; ++class_id) {
                    const float raw_score = static_cast<float>(
                        output[base + (5 + class_id) * stride_channel]);
                    const float class_score = sigmoid(raw_score);
                    if (class_score > best_class_score) {
                        best_class_score = class_score;
                        best_class_id = class_id;
                    }
                }

                if (best_class_id < 0) {
                    continue;
                }

                const float confidence = objectness * best_class_score;
                if (confidence < confidence_threshold_) {
                    continue;
                }

                const float center_x =
                    (sigmoid(tx) + grid_x) / static_cast<float>(grid_width_);
                const float center_y =
                    (sigmoid(ty) + grid_y) / static_cast<float>(grid_height_);
                const float anchor_width = kAnchors[anchor].first;
                const float anchor_height = kAnchors[anchor].second;
                const float box_width =
                    anchor_width * std::exp(tw) / static_cast<float>(grid_width_);
                const float box_height =
                    anchor_height * std::exp(th) / static_cast<float>(grid_height_);

                Detection detection{};
                detection.x1 = std::max(0.0f,
                    (center_x - box_width / 2.0f) * model_width_);
                detection.y1 = std::max(0.0f,
                    (center_y - box_height / 2.0f) * model_height_);
                detection.x2 = std::min(static_cast<float>(model_width_),
                    (center_x + box_width / 2.0f) * model_width_);
                detection.y2 = std::min(static_cast<float>(model_height_),
                    (center_y + box_height / 2.0f) * model_height_);
                detection.confidence = confidence;
                detection.class_id = best_class_id;
                detections.push_back(detection);
            }
        }
    }
}

void YoloDetector::apply_nms(std::vector<Detection>& detections) {
    std::sort(detections.begin(), detections.end(),
              [](const Detection& left, const Detection& right) {
                  return left.confidence > right.confidence;
              });

    std::vector<bool> suppressed(detections.size(), false);
    std::vector<Detection> final_detections;
    final_detections.reserve(static_cast<size_t>(max_detections_));

    for (size_t i = 0; i < detections.size() &&
         final_detections.size() < static_cast<size_t>(max_detections_);
         ++i) {
        if (suppressed[i]) {
            continue;
        }

        final_detections.push_back(detections[i]);
        for (size_t j = i + 1; j < detections.size(); ++j) {
            if (suppressed[j]) {
                continue;
            }

            const Detection& first = detections[i];
            const Detection& second = detections[j];
            const float left = std::max(first.x1, second.x1);
            const float top = std::max(first.y1, second.y1);
            const float right = std::min(first.x2, second.x2);
            const float bottom = std::min(first.y2, second.y2);
            const float intersection_width = std::max(0.0f, right - left);
            const float intersection_height = std::max(0.0f, bottom - top);
            const float intersection =
                intersection_width * intersection_height;
            const float first_area =
                (first.x2 - first.x1) * (first.y2 - first.y1);
            const float second_area =
                (second.x2 - second.x1) * (second.y2 - second.y1);
            const float union_area = first_area + second_area - intersection;
            if (union_area > 0.0f &&
                intersection / union_area > nms_iou_threshold_) {
                suppressed[j] = true;
            }
        }
    }

    detections.swap(final_detections);
}

} // namespace yolo_uat
