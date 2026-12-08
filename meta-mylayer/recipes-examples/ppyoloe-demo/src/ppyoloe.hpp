/*
 * PP-YOLOE+_s Object Detection Application
 *
 * Derived from PaddleDetection / PP-YOLOE+ (https://github.com/PaddlePaddle/PaddleDetection)
 * Copyright (C) 2022 PaddlePaddle Authors. Apache License 2.0.
 *
 * Modifications Copyright (C) 2026 Digital Media Professionals Inc.
 */

#ifndef PPYOLOE_HPP
#define PPYOLOE_HPP

#include "inference_common.hpp"
#include <vector>
#include <memory>
#include <chrono>
#include <string>
#include "a3000_inferencer.h"
#include "ppyoloe_config.hpp"

enum ExtBufferInNode { PPYOLOE_EXT_IN_IMAGE = 0, PPYOLOE_EXT_IN_COUNT };

/**
 * @struct PpyoloeSpeBuffer
 * @brief PP-YOLOE+_s-specific per-slot buffer data.
 *
 * PP-YOLOE+_s exports two output tensors (boxes + scores). To support
 * multi-model session switching, every buffer holds a separate memory
 * registration per session: input_data[session_idx][node_idx] and
 * output_data[session_idx][node_idx].
 */
struct PpyoloeSpeBuffer : public BufferSlot {
    std::vector<BoundingBox> boxes;
    // Each session needs separate memory registration.
    std::vector<std::vector<di1media::Memory>> input_data;        // [session][in_node]
    std::vector<std::vector<a3000_mem>>        in_external_mem;    // [session][in_node]
    std::vector<std::vector<di1media::Memory>> output_data;       // [session][out_node]
    std::vector<std::vector<a3000_mem>>        out_external_mem;   // [session][out_node]
};


class PpyoloePipeline : public InferencePipeline<PpyoloeSpeBuffer, PpyoloeConfig> {
public:
    PpyoloePipeline(const PpyoloeConfig& config);
    ~PpyoloePipeline();

protected:
    bool preprocess(BufferSlot& buf) override;
    std::string parse_output(PpyoloeSpeBuffer& ppyoloe_buf);
    bool run_inference(BufferSlot& buf) override;
    bool postprocess(BufferSlot& buf, float fps) override;

    // Model-specific members
    float confidence_threshold_;
    float iou_threshold_;
    int detect_limits_;

    // Multiple session management (mirrors yolov2)
    std::vector<std::unique_ptr<a3000::a3000_inferencer>> inferencers_;
    size_t current_session_idx_;
    float session_switch_interval_sec_;
    std::chrono::steady_clock::time_point last_session_switch_time_;
    std::string current_model_name_;
    std::vector<std::string> model_names_;

    // Session-local node infos. Each session must use its own node descriptors.
    std::vector<std::vector<a3000::a3000_node_info>> session_input_info_;
    std::vector<std::vector<a3000::a3000_node_info>> session_output_info_;
    std::vector<a3000::a3000_node_info> input_info_;   // copy of session 0 (identical shapes)
    std::vector<a3000::a3000_node_info> output_info_;  // copy of session 0 (identical shapes)
    std::string title_str_;

    // Output node roles, resolved from tensor shapes at startup.
    int boxes_idx_   = -1;   // output node with last dim == 4
    int scores_idx_  = -1;   // output node with last dim == num_classes
    int num_boxes_   = 0;
    int num_classes_ = 0;
    bool boxes_channel_major_  = false;  // true if box layout is [1, 4, N]
    bool scores_channel_major_ = false;  // true if score layout is [1, C, N]

    // Reused per-frame scratch for the channel-major score argmax (avoids reallocation).
    std::vector<float> best_score_;
    std::vector<int>   best_class_;

    // Preprocess normalization lookup tables (per channel, BGR plane order)
    di1media::Memory norm_table_[3];

    double dram_MBps_ = 0.0;
    double dram_MBpf_ = 0.0;
    std::chrono::steady_clock::time_point last_dram_sample_time_{};
    bool dram_sample_initialized_ = false;
    int cma_mb_ = 0;
    int temperature_ = 0;

    // Per-model last known values for comparison display
    std::vector<float>  per_model_inference_ms_;
    std::vector<double> per_model_dram_MBps_;
    std::vector<double> per_model_dram_MBpf_;

    // Info display configuration
    InfoDisplayConfig info_display_config_;

    // Session-switch helpers
    void update_session_if_needed();
    a3000::a3000_inferencer* get_current_inferencer();
};

#endif // PPYOLOE_HPP
