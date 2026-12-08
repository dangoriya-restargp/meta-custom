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
#include <fstream>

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

    Yolov2CocoConfig() {
        // Positional argument: model file (required unless --nb used)
        add_positional_arg("<model_path>", "Network binary model path (required)", model_path);

        // --nb flag: repeatable model path with optional display name
        // Format: --nb path[:display_name]
        add_options("--nb", "<path[:name]>", "Model path (repeatable, optional :display_name)",
            [this](const std::string& v) {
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

        // Confidence threshold
        add_options("--confidence", "<f>", "Confidence threshold (default: 0.25)",
            confidence_threshold);

        // NMS IoU threshold
        add_options("--iou", "<f>", "IoU threshold for NMS (default: 0.45)",
            nms_iou_threshold);

        // Max detections
        add_options("--max-detections", "<int>", "Maximum detections after NMS (default: 100)",
            max_detections);

        // Session switch interval
        add_options("--session-switch-interval", "<f>", "Model switch interval in seconds (default: 5.0)",
            session_switch_interval);

        // Config file path
        add_options("--config", "<path>", "Path to YAML config file (default: yolov2-coco.yaml)",
            config_file);

        // Help flag
        add_flag("--help", "Show help message",
            [this]() { show_help = true; });
    }

    /**
     * @brief Save current configuration to YAML file
     * Creates a beginner-friendly config file with comments
     */
    void save_to_yaml(const std::string& path) const {
        std::ofstream out(path);
        if (!out) {
            std::cerr << "Warning: Could not write config file: " << path << std::endl;
            return;
        }

        out << "# YOLOv2-COCO Demo Configuration File\n";
        out << "# Generated automatically - edit values as needed\n";
        out << "# Lines starting with # are comments\n\n";

        out << "# ============================================================\n";
        out << "# Model Configuration\n";
        out << "# ============================================================\n";
        out << "# Single model (used if model_paths is empty)\n";
        out << "model_path: \"" << model_path << "\"\n\n";

        out << "# Multiple models for A/B comparison (repeat --nb on command line)\n";
        out << "# Format: list of model paths\n";
        out << "model_paths: [";
        for (size_t i = 0; i < model_paths.size(); ++i) {
            out << "\"" << model_paths[i] << "\"";
            if (i + 1 < model_paths.size()) out << ", ";
        }
        out << "]\n\n";

        out << "# Display names for models (parallel to model_paths)\n";
        out << "model_display_names: [";
        for (size_t i = 0; i < model_display_names.size(); ++i) {
            out << "\"" << model_display_names[i] << "\"";
            if (i + 1 < model_display_names.size()) out << ", ";
        }
        out << "]\n\n";

        out << "# ============================================================\n";
        out << "# Detection Parameters\n";
        out << "# ============================================================\n";
        out << "# Minimum confidence score to keep a detection (0.0 - 1.0)\n";
        out << "# Lower = more detections but more false positives\n";
        out << "confidence_threshold: " << confidence_threshold << "\n\n";

        out << "# IoU threshold for Non-Maximum Suppression (0.0 - 1.0)\n";
        out << "# Lower = stricter overlap removal\n";
        out << "nms_iou_threshold: " << nms_iou_threshold << "\n\n";

        out << "# Maximum number of detections to keep after NMS\n";
        out << "max_detections: " << max_detections << "\n\n";

        out << "# ============================================================\n";
        out << "# Input/Output Configuration\n";
        out << "# ============================================================\n";
        out << "# Input mode: camera or image\n";
        out << "input_mode: " << (input_mode == InputMode::CAMERA ? "camera" : "image") << "\n";
        out << "image_folder: \"" << image_folder << "\"\n";
        out << "num_frames: " << num_frames << "\n";
        out << "num_images: " << num_images << "\n\n";

        out << "# Camera capture resolution (0 = default)\n";
        out << "width: " << width << "\n";
        out << "height: " << height << "\n\n";

        out << "# ============================================================\n";
        out << "# Display Configuration\n";
        out << "# ============================================================\n";
        out << "osd_width: " << osd_width << "\n";
        out << "osd_height: " << osd_height << "\n";
        out << "title: \"" << title << "\"\n";
        out << "fixed_fps: " << fixed_fps << "\n\n";

        out << "# ============================================================\n";
        out << "# Multi-Model Session Switching\n";
        out << "# ============================================================\n";
        out << "# Seconds between automatic model switches (0 = disabled)\n";
        out << "session_switch_interval: " << session_switch_interval << "\n\n";

        out << "# ============================================================\n";
        out << "# Info Display (OSD Overlay)\n";
        out << "# ============================================================\n";
        out << "show_fps: " << (info_display_config.show_fps ? "true" : "false") << "\n";
        out << "show_inference: " << (info_display_config.show_inference ? "true" : "false") << "\n";
        out << "show_memory: " << (info_display_config.show_memory ? "true" : "false") << "\n";
        out << "show_dram: " << (info_display_config.show_dram ? "true" : "false") << "\n";
        out << "show_dram_per_frame: " << (info_display_config.show_dram_per_frame ? "true" : "false") << "\n";
        out << "show_temperature: " << (info_display_config.show_temperature ? "true" : "false") << "\n";
        out << "show_title: " << (info_display_config.show_title ? "true" : "false") << "\n\n";

        out << "# ============================================================\n";
        out << "# Debug/Dump Options\n";
        out << "# ============================================================\n";
        out << "debug_dir: \"" << debug_dir << "\"\n";
        out << "dump_dir: \"" << dump_dir << "\"\n";
        out << "dump_format: " << (dump_format == ImageDumpFormat::JPEG ? "jpg" : "rgb") << "\n";
        out << "dump_quality: " << (dump_quality == DumpQuality::HIGH ? "high" : "low") << "\n";

        out.close();
        std::cout << "Configuration saved to: " << path << std::endl;
    }

    /**
     * @brief Load configuration from YAML file
     * @return true if loaded successfully
     */
    bool load_from_yaml(const std::string& path) {
        return parse_from_yaml(path);
    }

    /**
     * @brief Create default config file if it doesn't exist
     */
    void create_default_config_if_missing() {
        std::ifstream check(config_file);
        if (!check) {
            std::cout << "Config file not found, creating default: " << config_file << std::endl;
            save_to_yaml(config_file);
        }
    }

    void display_usage(const char* program_name) const override {
        std::cout << "YOLOv2-COCO Demo - Object Detection on A3000 NPU" << std::endl << std::endl;
        std::cout << "Model: ONNX Model Zoo YOLOv2-COCO (20 classes, 416x416 input)" << std::endl;
        std::cout << "Input:  [1, 3, 416, 416] (RGB, normalized /255)" << std::endl;
        std::cout << "Output: [1, 125, 13, 13] (5 anchors x (5 coords + 20 classes))" << std::endl << std::endl;
        
        std::cout << "Usage:" << std::endl;
        std::cout << "  Single model (positional):" << std::endl;
        std::cout << "    " << program_name << " model.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "  Single model (--nb flag):" << std::endl;
        std::cout << "    " << program_name << " --nb model.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "  Multiple models (auto-switch every N seconds):" << std::endl;
        std::cout << "    " << program_name << " --nb model1.bin --nb model2.bin --nb model3.bin [options]" << std::endl;
        std::cout << std::endl;
        std::cout << "Options:" << std::endl;
        std::cout << "  --confidence <f>              Confidence threshold 0.0-1.0 (default: 0.25)" << std::endl;
        std::cout << "  --iou <f>                     NMS IoU threshold 0.0-1.0 (default: 0.45)" << std::endl;
        std::cout << "  --max-detections <int>        Max detections after NMS (default: 100)" << std::endl;
        std::cout << "  --session-switch-interval <f> Model switch interval in seconds (default: 5.0)" << std::endl;
        std::cout << "  --config <path>               Config file path (default: yolov2-coco.yaml)" << std::endl;
        std::cout << "  --input-mode <camera|image>   Input mode (default: camera)" << std::endl;
        std::cout << "  --image-folder <path>         Image folder for image mode" << std::endl;
        std::cout << "  --osd-width <int>             OSD display width (default: 1280)" << std::endl;
        std::cout << "  --osd-height <int>            OSD display height (default: 720)" << std::endl;
        std::cout << "  --title <string>              Window title" << std::endl;
        std::cout << "  --fixed-fps <f>               Limit FPS (0 = unlimited)" << std::endl;
        std::cout << "  --dump-dir <path>             Save output frames to directory" << std::endl;
        std::cout << "  --help                        Show this help" << std::endl;
        std::cout << std::endl;
        std::cout << "Config file (YAML):" << std::endl;
        std::cout << "  On first run, a default 'yolov2-coco.yaml' is created." << std::endl;
        std::cout << "  Edit it to change settings without command-line args." << std::endl;
        std::cout << "  Command-line args override config file values." << std::endl;
    }
};
