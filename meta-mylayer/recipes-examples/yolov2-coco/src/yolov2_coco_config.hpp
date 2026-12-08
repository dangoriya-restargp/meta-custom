/*
 * YOLOv2-COCO Configuration
 * 
 * Handles command-line arguments and YAML config file for YOLOv2-COCO demo.
 * Creates default config file on first run for easy modification.
 */

#pragma once

#include "model_config.hpp"
#include <iostream>
#include <vector>
#include <string>

struct Yolov2CocoConfig : public AppConfig {
    // Model-specific configuration
    float confidence_threshold = 0.25f;    // Minimum detection confidence (0.0-1.0)
    float nms_iou_threshold = 0.45f;       // IoU threshold for NMS (0.0-1.0)
    int max_detections = 100;              // Maximum detections to keep after NMS
    std::vector<std::string> model_paths;  // Multiple models via --nb flag
    std::vector<std::string> model_display_names; // Optional display names
    float session_switch_interval = 5.0f;  // Auto-switch interval in seconds

    // Config file path
    std::string config_file = "yolov2-coco.yaml";

    Yolov2CocoConfig();

    /**
     * @brief Save current configuration to YAML file
     * Creates a beginner-friendly config file with comments
     */
    void save_to_yaml(const std::string& path) const;

    /**
     * @brief Load configuration from YAML file
     * @return true if loaded successfully
     */
    bool load_from_yaml(const std::string& path);

    /**
     * @brief Create default config file if it doesn't exist
     */
    void create_default_config_if_missing();

    void display_usage(const char* program_name) const override;
};