/*
 * PP-YOLOE+_s Object Detection Application
 *
 * Derived from PaddleDetection / PP-YOLOE+ (https://github.com/PaddlePaddle/PaddleDetection)
 * Copyright (C) 2022 PaddlePaddle Authors. Apache License 2.0.
 *
 * Modifications Copyright (C) 2026 Digital Media Professionals Inc.
 */

#include "main_common.hpp"
#include "ppyoloe.hpp"
#include <iostream>

int main(int argc, char* argv[]) {
    PpyoloeConfig config;
    config.model_path = "";
    config.image_folder = "input/images/";
    config.input_mode = InputMode::CAMERA;
    config.confidence_threshold = 0.3f;
    config.iou_threshold = 0.45f;
    config.num_frames = -1;
    config.osd_width = 1280;
    config.osd_height = 720;
    config.fixed_fps = 0.0f;  // Unlimited by default
    config.title = "PP-YOLOE+_s Demo";

    // Parse command-line arguments
    if (!config.parse_cli_args(argc, argv)) {
        config.display_all_help(argv[0]);
        return -1;
    }

    if (config.show_help) {
        config.display_all_help(argv[0]);
        return 0;
    }

    if (config.model_path.empty() && config.model_paths.empty()) {
        std::cerr << "Error: Network binary path is required." << std::endl;
        std::cerr << "Use: " << argv[0] << " model.bin" << std::endl;
        std::cerr << "  or: " << argv[0] << " --nb model.bin" << std::endl;
        std::cerr << "  or: " << argv[0] << " --nb model1.bin --nb model2.bin" << std::endl;
        config.display_all_help(argv[0]);
        return -1;
    }

    return run_common_main<PpyoloePipeline, PpyoloeConfig>(config, true);
}
