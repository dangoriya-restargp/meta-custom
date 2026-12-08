/*
 * YOLOv2-COCO Main Entry Point
 *
 * Simple object detection demo using YOLOv2-COCO model from ONNX Model Zoo
 * on A3000 NPU hardware.
 *
 * Model: https://github.com/onnx/models/tree/main/validated/vision/object_detection_segmentation/yolov2-coco
 * Input:  [1, 3, 416, 416] (RGB, normalized /255)
 * Output: [1, 125, 13, 13] (5 anchors x (5 coords + 20 classes))
 */

#include "yolov2_coco.hpp"
#include "yolov2_coco_config.hpp"
#include "main_common.hpp"
#include <iostream>

int main(int argc, char* argv[]) {
    // Create configuration with defaults
    Yolov2CocoConfig config;
    config.model_path = "";
    config.image_folder = "input/images/";
    config.input_mode = InputMode::CAMERA;
    config.confidence_threshold = 0.25f;
    config.nms_iou_threshold = 0.45f;
    config.max_detections = 100;
    config.num_frames = -1;           // Infinite frames in camera mode
    config.osd_width = 1280;
    config.osd_height = 720;
    config.fixed_fps = 0.0f;          // Unlimited FPS
    config.title = "YOLOv2-COCO Demo";
    config.config_file = "yolov2-coco.yaml";

    // Parse command-line arguments
    if (!config.parse_cli_args(argc, argv)) {
        config.display_all_help(argv[0]);
        return -1;
    }

    // Show help if requested
    if (config.show_help) {
        config.display_all_help(argv[0]);
        return 0;
    }

    // Check if model path is provided
    if (config.model_path.empty() && config.model_paths.empty()) {
        std::cerr << "Error: Network binary model path is required." << std::endl;
        std::cerr << "Use: " << argv[0] << " model.bin" << std::endl;
        std::cerr << "  or: " << argv[0] << " --nb model.bin" << std::endl;
        std::cerr << "  or: " << argv[0] << " --nb model1.bin --nb model2.bin" << std::endl;
        config.display_all_help(argv[0]);
        return -1;
    }

    // Create default config file if it doesn't exist
    config.create_default_config_if_missing();

    // Load config from YAML file (command-line args override YAML)
    if (!config.config_file.empty()) {
        config.load_from_yaml(config.config_file);
    }

    // Display current configuration
    config.display_config();

    // Run the inference pipeline
    return run_common_main<Yolov2CocoPipeline, Yolov2CocoConfig>(config, true);
}
