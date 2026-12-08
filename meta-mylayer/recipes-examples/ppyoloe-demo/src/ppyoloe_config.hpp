/*
 * PP-YOLOE+_s Object Detection Application
 *
 * Derived from PaddleDetection / PP-YOLOE+ (https://github.com/PaddlePaddle/PaddleDetection)
 * Copyright (C) 2022 PaddlePaddle Authors. Apache License 2.0.
 *
 * Modifications Copyright (C) 2026 Digital Media Professionals Inc.
 */

#pragma once

#include "model_config.hpp"
#include <iostream>
#include <vector>

struct PpyoloeConfig : public AppConfig {
    // Model-specific configuration fields
    float confidence_threshold = 0.3f;
    float iou_threshold = 0.45f;
    std::vector<std::string> model_paths;          // For single/multiple models via --nb
    std::vector<std::string> model_display_names;  // Optional display names (parallel to model_paths)
    float session_switch_interval = 5.0f;          // Default: 5 seconds

    PpyoloeConfig() {
        // Model can be specified via positional arg or --nb (repeatable).
        // Format: --nb path[:display_name]
        add_positional_arg("<model_path>", "Network binary model path (required)",         model_path);

        add_options("--nb", "<path[:name]>", "Model path (repeatable, optional :display_name)",
            [this](const std::string& v){
                std::string path = v;
                std::string display_name;
                size_t colon_pos = v.find(':');
                if (colon_pos != std::string::npos) {
                    path = v.substr(0, colon_pos);
                    display_name = v.substr(colon_pos + 1);
                }
                model_paths.push_back(path);
                model_display_names.push_back(display_name);
                if (model_path.empty()) {
                    model_path = path;
                }
            });
        add_options("--confidence", "<f>",    "Confidence threshold (default: 0.3)",       confidence_threshold);
        add_options("--iou",        "<f>",    "IoU (NMS) threshold (default: 0.45)",       iou_threshold);
        add_options("--session-switch-interval", "<f>", "Session switch interval in seconds (default: 5.0)",
            session_switch_interval);
    }

    void display_usage(const char* program_name) const override {
        std::cout << "PP-YOLOE+_s Demo - Multi-Model Session Switching" << std::endl << std::endl;
        std::cout << "Usage:" << std::endl;
        std::cout << "  Single model (positional):" << std::endl;
        std::cout << "    " << program_name << " model.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "  Single model (--nb flag):" << std::endl;
        std::cout << "    " << program_name << " --nb model.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "  Multiple models (A/B test with automatic switching, repeat --nb):" << std::endl;
        std::cout << "    " << program_name << " --nb model1.bin --nb model2.bin --nb model3.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "Options:" << std::endl;
        std::cout << "  --confidence <f>              Confidence threshold (default: 0.3)" << std::endl;
        std::cout << "  --iou <f>                     IoU (NMS) threshold (default: 0.45)" << std::endl;
        std::cout << "  --session-switch-interval <f> Model switching interval in seconds (default: 5.0)" << std::endl;
    }
};
