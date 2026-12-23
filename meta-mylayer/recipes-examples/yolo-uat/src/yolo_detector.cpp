/*
 * Small YOLOv2-COCO inference wrapper for the A3000 NPU.
 *
 * This file intentionally does not depend on the camera or DRM display.
 *
 * Beginner workflow:
 *   1. Receive one camera frame in ICA1 format.
 *   2. Resize and normalize it to the 416x416 RGB model input.
 *   3. Run the converted YOLOv2 network on the A3000.
 *   4. Decode the [1,425,13,13] output tensor.
 *   5. Filter weak predictions and remove duplicate boxes with NMS.
 *   6. Return detections in 416x416 model coordinates.
 *
 * The camera/display code converts these model coordinates to monitor coordinates.
 */

#include "yolo_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cfloat>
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

const char* kCocoClasses80[] = {
    "person", "bicycle", "car", "motorcycle", "airplane",
    "bus", "train", "truck", "boat", "traffic light",
    "fire hydrant", "stop sign", "parking meter", "bench", "bird",
    "cat", "dog", "horse", "sheep", "cow",
    "elephant", "bear", "zebra", "giraffe", "backpack",
    "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat",
    "baseball glove", "skateboard", "surfboard", "tennis racket",
    "bottle", "wine glass", "cup", "fork", "knife",
    "spoon", "bowl", "banana", "apple", "sandwich",
    "orange", "broccoli", "carrot", "hot dog", "pizza",
    "donut", "cake", "chair", "couch", "potted plant",
    "bed", "dining table", "toilet", "tv", "laptop",
    "mouse", "remote", "keyboard", "cell phone", "microwave",
    "oven", "toaster", "sink", "refrigerator", "book",
    "clock", "vase", "scissors", "teddy bear", "hair dryer",
    "toothbrush"
};

// Typical box sizes used by the official YOLOv2-COCO model.
// Each grid cell uses all five anchor pairs to predict five possible boxes.
// Using anchors from another YOLO model or version produces wrong box sizes.
const std::pair<float, float> kAnchors[] = {
    {0.57273f, 0.677385f},
    {1.87446f, 2.06253f},
    {3.33843f, 5.47434f},
    {7.88282f, 3.52778f},
    {9.77052f, 9.16828f}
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
    // Constructor prepares the complete model once. Every later detect()
    // call should only reuse the already allocated input/output memory.
    ready_ = initialize();
}

YoloDetector::~YoloDetector() {
    // Cleanup order: unregister NPU memory, finalize the session, delete the
    // inferencer, and then free the normalization lookup table.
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
    // 1. Initialize the shared A3000 inferencer library.
    if (!a3000::a3000_inferencer::initialize()) {
        last_error_ = "Failed to initialize the A3000 inferencer";
        return false;
    }

    inferencer_ = new (std::nothrow) a3000::a3000_inferencer();
    if (!inferencer_) {
        last_error_ = "Failed to allocate the A3000 inferencer";
        return false;
    }

    // 2. Load the converted .bin model and create an NPU session.
    if (!inferencer_->inference_session(model_path_.c_str())) {
        last_error_ = inferencer_->get_last_error_message();
        if (last_error_.empty()) {
            last_error_ = "Failed to load model binary";
        }
        return false;
    }

    // 3. Ask the session for input and output node information.
    // We use these values instead of assuming every converted model has the
    // same tensor shape or data type.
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

    // 4. Read tensor dimensions.
    // The official YOLOv2-COCO output has 425 channels:
    // 425 = 5 anchors * (5 values + 80 COCO classes).
    // NCHW means [batch, channels, height, width].
    const int output_channels = static_cast<int>(output_shape[1]);
    grid_height_ = static_cast<int>(output_shape[2]);
    grid_width_ = static_cast<int>(output_shape[3]);

    std::cout << "Model I/O shapes:"
              << " input[" << input_shape[0] << "," << input_shape[1]
              << "," << input_shape[2] << "," << input_shape[3] << "]"
              << " output[" << output_shape[0] << "," << output_shape[1]
              << "," << output_shape[2] << "," << output_shape[3] << "]"
              << std::endl;

    num_anchors_ = 5;
    if (output_channels < 5 * num_anchors_ ||
        (output_channels - 5 * num_anchors_) % num_anchors_ != 0) {
        last_error_ = "Unsupported YOLOv2 output channel layout";
        return false;
    }
    num_classes_ = output_channels / num_anchors_ - 5;
    if (num_classes_ != 20 && num_classes_ != 80) {
        last_error_ = "Unsupported YOLOv2 class count; expected 20 or 80";
        return false;
    }

    // 5. Build the pixel-to-FP16 normalization table.
    // YOLOv2 training/preprocessing treats each RGB pixel as value / 255.
    if (!prepare_normalization_table()) {
        last_error_ = "Failed to prepare the RGB normalization table";
        return false;
    }

    // 6. Allocate one caller-owned CMA input buffer and output buffer.
    // Reusing these buffers is faster and avoids allocating memory for every frame.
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
    // The model receives values from 0.0 to 1.0, not 0 to 255.
    // This lookup table stores every possible RGB value (0-255) as FP16 / 255.
    // Di1Media uses the table while converting and resizing the camera frame.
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

    // 1. Create a view over the model's allocated CMA input buffer.
    // The final tensor layout is RGB planar, FP16, and 416x416.
    di1media::Image model_input(
        model_width_, model_height_,
        input_memory_.pa,
        input_memory_.va,
        di1media::VIDEO_FMT_RGB888_PLANE,
        input_memory_.size);

    // 2. Preprocess: resize camera RGB to exactly 416x416 and normalize pixels.
    // Keep this behavior identical to the Windows reference code.
    if (di1media::image_preproc(
            &model_input, &camera_frame, false, normalization_table_) < 0) {
        last_error_ = "Failed to preprocess camera frame for YOLOv2";
        return false;
    }

    // 3. Run the model on the A3000.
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

    // 4. Read the [1,425,13,13] FP16 result.
    const __fp16* output = reinterpret_cast<const __fp16*>(output_memory_.va);

    // 5. Decode all anchors and apply NMS to remove duplicate detections.
    decode_output(output, detections);
    apply_nms(detections);

    // Print a short diagnostic once per 30 inference calls. This is useful for
    // confirming that the NPU output decodes into real detections.
    static uint32_t diagnostic_count = 0;
    if ((++diagnostic_count % 30) == 0) {
        std::cout << "[YOLO] detections=" << detections.size();
        if (!detections.empty()) {
            std::cout << " top=["
                      << detections[0].x1 << ","
                      << detections[0].y1 << ","
                      << detections[0].x2 << ","
                      << detections[0].y2 << "]"
                      << " class=" << detections[0].class_id
                      << " confidence=" << detections[0].confidence;
        }
        std::cout << std::endl;
    }
    return true;
}

float YoloDetector::sigmoid(float value) const {
    // Sigmoid converts one raw value to a probability from 0.0 to 1.0.
    // It is used for box offsets and objectness.
    return 1.0f / (1.0f + std::exp(-value));
}

const char* YoloDetector::class_name(int class_id) const {
    if (num_classes_ == 80 &&
        class_id >= 0 && class_id < 80) {
        return kCocoClasses80[class_id];
    }
    if (num_classes_ == 20 &&
        class_id >= 0 && class_id < 20) {
        return kCocoClasses20[class_id];
    }
    return "unknown";
}

void YoloDetector::decode_output(const __fp16* output,
                                 std::vector<Detection>& detections) {
    detections.clear();

    // YOLOv2 splits the image into a 13x13 grid.
    // Each grid cell has 5 anchors. The official 80-class model stores:
    // tx, ty, tw, th, objectness, and 80 class probabilities per anchor.
    // Channel layout: [anchor][value][grid_y][grid_x].
    const int channels_per_anchor = 5 + num_classes_;
    const int stride_height = grid_width_;
    const int stride_channel = grid_height_ * grid_width_;

    for (int grid_y = 0; grid_y < grid_height_; ++grid_y) {
        for (int grid_x = 0; grid_x < grid_width_; ++grid_x) {
            for (int anchor = 0; anchor < num_anchors_; ++anchor) {
                const int base = anchor * channels_per_anchor * stride_channel
                               + grid_y * stride_height + grid_x;

                // tx/ty locate the box center inside this grid cell.
                // tw/th adjust the selected anchor's width and height.
                const float tx = static_cast<float>(output[base]);
                const float ty = static_cast<float>(output[base + stride_channel]);
                const float tw = std::max(-10.0f, std::min(
                    10.0f, static_cast<float>(output[base + 2 * stride_channel])));
                const float th = std::max(-10.0f, std::min(
                    10.0f, static_cast<float>(output[base + 3 * stride_channel])));
                const float objectness =
                    sigmoid(static_cast<float>(output[base + 4 * stride_channel]));

                // Softmax chooses the most likely of the 80 COCO classes.
                // Using independent sigmoid values here would be incorrect.
                float max_class_raw = -FLT_MAX;
                for (int class_id = 0; class_id < num_classes_; ++class_id) {
                    max_class_raw = std::max(max_class_raw,
                        static_cast<float>(
                            output[base + (5 + class_id) * stride_channel]));
                }

                float class_sum = 0.0f;
                int best_class_id = -1;
                float best_class_score = 0.0f;
                for (int class_id = 0; class_id < num_classes_; ++class_id) {
                    const float raw_score = static_cast<float>(
                        output[base + (5 + class_id) * stride_channel]);
                    const float exp_score = std::exp(raw_score - max_class_raw);
                    class_sum += exp_score;
                    if (exp_score > best_class_score) {
                        best_class_score = exp_score;
                        best_class_id = class_id;
                    }
                }
                best_class_score /= class_sum;

                if (best_class_id < 0) {
                    continue;
                }

                const float confidence = objectness * best_class_score;
                if (confidence < confidence_threshold_) {
                    continue;
                }

                // Convert YOLO grid coordinates into a final 416x416 box.
                // The box starts as center_x/center_y and is converted to
                // x1/y1/x2/y2, which is easier to draw and pass to NMS.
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
    // NMS means Non-Maximum Suppression.
    // It removes duplicate boxes for the same object while keeping the box
    // with the highest confidence. NMS is processed separately per COCO class.
    std::sort(detections.begin(), detections.end(),
              [](const Detection& left, const Detection& right) {
                  return left.confidence > right.confidence;
              });

    std::vector<Detection> final_detections;
    final_detections.reserve(static_cast<size_t>(max_detections_));

    for (int class_id = 0; class_id < num_classes_; ++class_id) {
        std::vector<bool> suppressed(detections.size(), false);
        for (size_t i = 0; i < detections.size() &&
             final_detections.size() < static_cast<size_t>(max_detections_);
             ++i) {
            if (suppressed[i] || detections[i].class_id != class_id) {
                continue;
            }

            final_detections.push_back(detections[i]);
            for (size_t j = i + 1; j < detections.size(); ++j) {
                if (suppressed[j] ||
                    detections[j].class_id != class_id) {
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
    }

    detections.swap(final_detections);
}

} // namespace yolo_uat
