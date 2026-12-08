/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#pragma once
#include "parser_utils.hpp"
#include "utils.hpp"
#include <iostream>
#include <limits>
#include <functional>
#include <memory>
#include <stdexcept>

// Common function that handles the shared main logic
template<typename PipelineType, typename ConfigType>
int run_common_main(const ConfigType& config, bool multithread = true) {
    std::cout << "================================================" << std::endl;
    config.display_config();
    std::cout << "================================================" << std::endl;

    try {
        // Create the pipeline and run it
        auto pipeline = std::make_unique<PipelineType>(config);
        if (config.input_mode == InputMode::CAMERA) {
            std::cout << "running camera mode" << std::endl;
            return pipeline->run_camera_mode(config.width, config.height, multithread);
        } else if (config.input_mode == InputMode::CAMERA_LIVE) {
            std::cout << "running camera-live mode" << std::endl;
            return pipeline->run_camera_mode_live(config.width, config.height);
        } else {
            std::cout << "running image mode" << std::endl;
            if (config.num_images > 0) {
                return pipeline->run_image_mode(config.num_images);
            } else {
                // fallback: process all images
                return pipeline->run_image_mode(std::numeric_limits<int>::max());
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "Fatal pipeline error: " << e.what() << std::endl;
        // Pipeline construction can throw after the OSD/DRM planes are already up (a later stage
        // of a multi-stage constructor); safe to call unconditionally, no-op otherwise.
        deinit_osd();
        return -1;
    }
}
