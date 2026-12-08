/*
 * YOLOv2-COCO Main Pipeline Implementation
 *
 * This implements the complete inference pipeline for YOLOv2-COCO on A3000:
 * 1. preprocess()   - Convert camera frame to normalized RGB tensor
 * 2. run_inference() - Execute model on A3000 NPU
 * 3. postprocess()  - Decode output, apply NMS, draw boxes on OSD
 */

#include "yolov2_coco.hpp"
#include <fstream>
#include <iostream>
#include <cstring>
#include <cmath>
#include <chrono>
#include <algorithm>
#include "vgaux.h"

namespace {

// Extract filename from full path (used as default display name)
std::string get_filename(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) return path;
    return path.substr(pos + 1);
}

// YOLOv2 normalization: simple /255 (no mean/std subtraction)
// Input is RGB planar from HW preprocessor
static const float YOLOV2_MEAN_RGB[3] = {0.0f, 0.0f, 0.0f};
static const float YOLOV2_STD_RGB[3]  = {255.0f, 255.0f, 255.0f};

// YOLOv2-COCO uses RGB, HW preproc emits RGB planar - no swap needed
static const bool SWAP_RB_PLANES = false;

} // anonymous namespace

Yolov2CocoPipeline::Yolov2CocoPipeline(const Yolov2CocoConfig& config)
    : InferencePipeline<Yolov2SpeBuffer, Yolov2CocoConfig>(config)
{
    // Copy config values for easy access
    confidence_threshold_ = config.confidence_threshold;
    nms_iou_threshold_ = config.nms_iou_threshold;
    max_detections_ = config.max_detections;

    info_display_config_ = config.info_display_config;
    current_session_idx_ = 0;
    session_switch_interval_sec_ = config.session_switch_interval;
    last_session_switch_time_ = std::chrono::steady_clock::now();

    // Initialize A3000 inferencer library
    init_memory_baseline();
    if (!a3000::a3000_inferencer::initialize()) {
        std::cerr << "Failed to initialize a3000 inferencer" << std::endl;
        exit(1);
    }

    // Collect all model paths from config
    std::vector<std::string> models_to_load;
    if (!config.model_paths.empty()) {
        models_to_load = config.model_paths;
    } else if (!config.model_path.empty()) {
        models_to_load.push_back(config.model_path);
    } else {
        std::cerr << "ERROR: No model path specified" << std::endl;
        std::cerr << "Use: yolov2-coco model.bin  or  yolov2-coco --nb model1.bin --nb model2.bin" << std::endl;
        exit(1);
    }

    // Initialize all inferencer sessions (one per model)
    for (size_t i = 0; i < models_to_load.size(); ++i) {
        const auto& model_path = models_to_load[i];
        auto inf = std::make_unique<a3000::a3000_inferencer>();
        
        std::cout << "Loading model " << i << ": " << model_path << std::endl;
        if (!inf->inference_session(model_path.c_str())) {
            std::cerr << "Failed to load model " << i << " (" << model_path << "): "
                      << inf->get_last_error_message() << std::endl;
            exit(1);
        }
        inf->reset_dram_counters();

        // Use display name if provided, otherwise use filename
        if (i < config.model_display_names.size() && !config.model_display_names[i].empty()) {
            model_names_.push_back(config.model_display_names[i]);
        } else {
            model_names_.push_back(get_filename(model_path));
        }
        inferencers_.push_back(std::move(inf));
    }

    // Get I/O info for each session
    session_input_info_.resize(inferencers_.size());
    session_output_info_.resize(inferencers_.size());
    for (size_t sess_idx = 0; sess_idx < inferencers_.size(); ++sess_idx) {
        session_input_info_[sess_idx]  = inferencers_[sess_idx]->get_input_info();
        session_output_info_[sess_idx] = inferencers_[sess_idx]->get_output_info();
        
        if (session_input_info_[sess_idx].empty() || session_output_info_[sess_idx].empty()) {
            std::cerr << "ERROR: input/output info is empty at session " << sess_idx << std::endl;
            exit(1);
        }
    }

    // Use first session's info as reference (all models should have same layout)
    input_info_  = session_input_info_[0];
    output_info_ = session_output_info_[0];

    if (input_info_.empty() || output_info_.empty()) {
        std::cerr << "ERROR: input/output info is empty!" << std::endl;
        exit(1);
    }

    // Extract input tensor dimensions
    auto shape = input_info_[0].shapes();
    if (shape.size() < 4) {
        std::cerr << "ERROR: Model input tensor shape is invalid. Expected NCHW, got " << shape.size() << " dims" << std::endl;
        exit(1);
    }

    // Input is NCHW: [batch, channels, height, width]
    channels_ = shape[1];
    height_   = shape[2];
    width_    = shape[3];

    if (channels_ != 3 || height_ != 416 || width_ != 416) {
        std::cerr << "WARNING: Expected input [1, 3, 416, 416], got [" 
                  << shape[0] << ", " << channels_ << ", " << height_ << ", " << width_ << "]" << std::endl;
    }

    input_bytes_ = input_info_[0].bytes();

    // Extract output tensor dimensions
    auto out_shape = output_info_[0].shapes();
    if (out_shape.size() < 4) {
        std::cerr << "ERROR: Model output tensor shape is invalid" << std::endl;
        exit(1);
    }

    // Output is [1, 125, 13, 13] for YOLOv2-COCO
    grid_h_ = out_shape[2];
    grid_w_ = out_shape[3];
    output_channels_ = out_shape[1];  // Should be 125
    num_anchors_ = 5;
    num_classes_ = 20;

    std::cout << "Model loaded successfully:" << std::endl;
    std::cout << "  Input:  [" << shape[0] << ", " << channels_ << ", " << height_ << ", " << width_ << "]" << std::endl;
    std::cout << "  Output: [" << out_shape[0] << ", " << output_channels_ << ", " << grid_h_ << ", " << grid_w_ << "]" << std::endl;
    std::cout << "  Anchors: " << num_anchors_ << ", Classes: " << num_classes_ << std::endl;

    // Build normalization lookup tables (RGB planar, /255)
    static uint16_t lut[3][256];
    const uint16_t* premade[3] = {lut[0], lut[1], lut[2]};
    for (int c = 0; c < 3; ++c) {
        for (int v = 0; v < 256; ++v) {
            __fp16 nv = (__fp16)(((float)v - YOLOV2_MEAN_RGB[c]) / YOLOV2_STD_RGB[c]);
            std::memcpy(&lut[c][v], &nv, sizeof(uint16_t));
        }
    }
    if (di1media::prepare_normalize_lookup_table(norm_table_, premade) < 0) {
        std::cerr << "Failed to prepare normalization lookup table" << std::endl;
        exit(1);
    }

    // Allocate input/output memory for each buffer slot and each session
    const size_t num_out = output_info_.size();
    for (auto& buf : buffers_) {
        Yolov2SpeBuffer& rb = get_spe_buf(*buf);

        rb.input_data.resize(inferencers_.size());
        rb.in_external_mem.resize(inferencers_.size());
        rb.output_data.resize(inferencers_.size());
        rb.out_external_mem.resize(inferencers_.size());

        for (size_t sess_idx = 0; sess_idx < inferencers_.size(); ++sess_idx) {
            // Input (single node)
            rb.input_data[sess_idx].resize(1);
            rb.in_external_mem[sess_idx].resize(1);
            rb.input_data[sess_idx][0].alloc(input_bytes_);
            rb.in_external_mem[sess_idx][0] = inferencers_[sess_idx]->register_external_memory(
                &session_input_info_[sess_idx][0],
                (uint8_t*)rb.input_data[sess_idx][0].va,
                rb.input_data[sess_idx][0].pa,
                (long int)rb.input_data[sess_idx][0].size);

            // Output (single node)
            rb.output_data[sess_idx].resize(num_out);
            rb.out_external_mem[sess_idx].resize(num_out);
            for (size_t i = 0; i < num_out; ++i) {
                rb.output_data[sess_idx][i].alloc(session_output_info_[sess_idx][i].bytes());
                rb.out_external_mem[sess_idx][i] = inferencers_[sess_idx]->register_external_memory(
                    &session_output_info_[sess_idx][i],
                    (uint8_t*)rb.output_data[sess_idx][i].va,
                    rb.output_data[sess_idx][i].pa,
                    (long int)rb.output_data[sess_idx][i].size);
            }
        }
    }

    // Initialize per-model tracking
    current_model_name_ = model_names_[0];
    per_model_inference_ms_.resize(inferencers_.size(), 0.0f);
    per_model_dram_MBps_.resize(inferencers_.size(), 0.0);
    per_model_dram_MBpf_.resize(inferencers_.size(), 0.0);
}

Yolov2CocoPipeline::~Yolov2CocoPipeline() {
    // Free allocated memory
    for (auto& buf : buffers_) {
        Yolov2SpeBuffer& rb = get_spe_buf(*buf);
        for (size_t sess_idx = 0; sess_idx < rb.input_data.size(); ++sess_idx) {
            for (auto& m : rb.input_data[sess_idx])  m.free();
        }
        for (size_t sess_idx = 0; sess_idx < rb.output_data.size(); ++sess_idx) {
            for (auto& m : rb.output_data[sess_idx]) m.free();
        }
    }
    di1media::free_normalize_lookup_table(norm_table_);

    // Finalize inferencers
    for (auto& inf : inferencers_) {
        if (inf) inf->finalize();
    }
}

a3000::a3000_inferencer* Yolov2CocoPipeline::get_current_inferencer() {
    if (current_session_idx_ >= inferencers_.size()) {
        current_session_idx_ = 0;
    }
    return inferencers_[current_session_idx_].get();
}

void Yolov2CocoPipeline::update_session_if_needed() {
    if (inferencers_.size() <= 1) return;  // No switching for single model

    auto now = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration<float>(now - last_session_switch_time_).count();
    if (elapsed >= session_switch_interval_sec_) {
        current_session_idx_ = (current_session_idx_ + 1) % inferencers_.size();
        last_session_switch_time_ = now;
        if (current_session_idx_ < model_names_.size()) {
            current_model_name_ = model_names_[current_session_idx_];
        }
    }
}

bool Yolov2CocoPipeline::preprocess(BufferSlot& buf) {
    // Switch session at frame boundary
    update_session_if_needed();

    Yolov2SpeBuffer& rb = get_spe_buf(buf);

    // Prepare RGB888 planar image for HW preprocessor
    di1media::Image rgb_data;
    rgb_data.width  = width_;
    rgb_data.height = height_;
    rgb_data.fmt    = di1media::VIDEO_FMT_RGB888_PLANE;
    rgb_data.va     = rb.input_data[current_session_idx_][0].va;
    rgb_data.pa     = rb.input_data[current_session_idx_][0].pa;
    rgb_data.size   = rb.input_data[current_session_idx_][0].size;

    // HW preprocessor: resize + letterbox + normalize (/255)
    // keep_aspect=true preserves aspect ratio (letterbox), which we undo in postprocess
    int aspect_changed = di1media::image_preproc(&rgb_data, &buf.ica1_frame, true, norm_table_);
    if (0 > aspect_changed) {
        std::cerr << "Failed to preprocess image to " << width_ << " x " << height_ << std::endl;
        return false;
    }

    // No R/B swap needed (YOLOv2-COCO is RGB, HW emits RGB)
    if (SWAP_RB_PLANES) {
        const size_t plane_bytes = (size_t)width_ * height_ * sizeof(__fp16);
        uint8_t* base = (uint8_t*)rb.input_data[current_session_idx_][0].va;
        std::vector<uint8_t> tmp(plane_bytes);
        std::memcpy(tmp.data(), base, plane_bytes);              // R
        std::memcpy(base, base + 2 * plane_bytes, plane_bytes);  // B -> plane0
        std::memcpy(base + 2 * plane_bytes, tmp.data(), plane_bytes); // R -> plane2
    }

    return true;
}

bool Yolov2CocoPipeline::run_inference(BufferSlot& buf) {
    Yolov2SpeBuffer& rb = get_spe_buf(buf);

    auto& active_input_info  = session_input_info_[current_session_idx_];
    auto& active_output_info = session_output_info_[current_session_idx_];

    // Switch input memory
    active_input_info[0].switch_mem(rb.in_external_mem[current_session_idx_][0]);

    // Switch output memories
    for (size_t i = 0; i < active_output_info.size(); ++i) {
        active_output_info[i].switch_mem(rb.out_external_mem[current_session_idx_][i]);
    }

    // Run inference
    auto* current_inf = get_current_inferencer();
    bool status = current_inf->run(active_input_info, active_output_info);
    if (!status) {
        std::cerr << "ERROR: Inference failed!" << std::endl;
        return false;
    }

    return true;
}

void Yolov2CocoPipeline::decode_output(const __fp16* output, std::vector<YoloBox>& boxes) {
    boxes.clear();
    boxes.reserve(grid_h_ * grid_w_ * num_anchors_);

    // Output layout: [1, 125, 13, 13] = [batch, channels, grid_h, grid_w]
    // 125 channels = 5 anchors * (5 coords + 20 classes)
    // For each anchor: [tx, ty, tw, th, tobject, class_0, ..., class_19]

    const int channels_per_anchor = 5 + num_classes_;  // 25
    const int stride_h = grid_w_;                       // 13
    const int stride_c = grid_h_ * grid_w_;             // 169

    for (int gy = 0; gy < grid_h_; ++gy) {
        for (int gx = 0; gx < grid_w_; ++gx) {
            for (int a = 0; a < num_anchors_; ++a) {
                // Base index for this anchor at this grid cell
                int base_idx = a * channels_per_anchor * stride_c + gy * stride_h + gx;

                // Extract raw predictions
                float tx = (float)output[base_idx + 0 * stride_c];
                float ty = (float)output[base_idx + 1 * stride_c];
                float tw = (float)output[base_idx + 2 * stride_c];
                float th = (float)output[base_idx + 3 * stride_c];
                float tobject = (float)output[base_idx + 4 * stride_c];

                // Apply sigmoid to tx, ty, tobject
                float cx = (sigmoid(tx) + gx) / grid_w_;  // Center x (normalized 0-1)
                float cy = (sigmoid(ty) + gy) / grid_h_;  // Center y (normalized 0-1)
                float obj = sigmoid(tobject);              // Objectness score

                // Get anchor dimensions
                float anchor_w = YOLOV2_ANCHORS[a].first;
                float anchor_h = YOLOV2_ANCHORS[a].second;

                // Decode width/height: bw = anchor_w * exp(tw), bh = anchor_h * exp(th)
                float bw = anchor_w * expf(tw) / grid_w_;  // Normalized width
                float bh = anchor_h * expf(th) / grid_h_;  // Normalized height

                // Find best class
                float best_class_score = 0.0f;
                int best_class_id = -1;
                for (int c = 0; c < num_classes_; ++c) {
                    float cls_score = (float)output[base_idx + (5 + c) * stride_c];
                    cls_score = sigmoid(cls_score);  // Class probability
                    if (cls_score > best_class_score) {
                        best_class_score = cls_score;
                        best_class_id = c;
                    }
                }

                // Combined confidence = objectness * class probability
                float confidence = obj * best_class_score;

                // Filter by confidence threshold early
                if (confidence < confidence_threshold_) continue;
                if (best_class_id < 0) continue;

                // Convert to pixel coordinates (in model input space: 416x416)
                float x1 = (cx - bw / 2) * width_;
                float y1 = (cy - bh / 2) * height_;
                float x2 = (cx + bw / 2) * width_;
                float y2 = (cy + bh / 2) * height_;

                // Clamp to image boundaries
                x1 = std::max(0.0f, std::min(x1, (float)width_));
                y1 = std::max(0.0f, std::min(y1, (float)height_));
                x2 = std::max(0.0f, std::min(x2, (float)width_));
                y2 = std::max(0.0f, std::min(y2, (float)height_));

                YoloBox box;
                box.x1 = x1;
                box.y1 = y1;
                box.x2 = x2;
                box.y2 = y2;
                box.confidence = confidence;
                box.class_id = best_class_id;

                boxes.push_back(box);
            }
        }
    }
}

void Yolov2CocoPipeline::apply_nms(std::vector<YoloBox>& boxes, std::vector<BoundingBox>& output) {
    // Sort by confidence descending
    std::sort(boxes.begin(), boxes.end(), 
        [](const YoloBox& a, const YoloBox& b) { return a.confidence > b.confidence; });

    std::vector<bool> suppressed(boxes.size(), false);
    output.clear();
    output.reserve(max_detections_);

    for (size_t i = 0; i < boxes.size() && output.size() < (size_t)max_detections_; ++i) {
        if (suppressed[i]) continue;

        const YoloBox& box_i = boxes[i];
        
        // Convert to BoundingBox for drawing
        BoundingBox out_box;
        out_box.two_corners.x1 = box_i.x1;
        out_box.two_corners.y1 = box_i.y1;
        out_box.two_corners.x2 = box_i.x2;
        out_box.two_corners.y2 = box_i.y2;
        out_box.detectType = DetectionType2Corners;
        out_box.score = box_i.confidence;
        out_box.label = box_i.class_id;
        output.push_back(out_box);

        // Suppress overlapping boxes
        for (size_t j = i + 1; j < boxes.size(); ++j) {
            if (suppressed[j]) continue;

            const YoloBox& box_j = boxes[j];

            // Calculate IoU
            float inter_x1 = std::max(box_i.x1, box_j.x1);
            float inter_y1 = std::max(box_i.y1, box_j.y1);
            float inter_x2 = std::min(box_i.x2, box_j.x2);
            float inter_y2 = std::min(box_i.y2, box_j.y2);

            if (inter_x2 > inter_x1 && inter_y2 > inter_y1) {
                float inter_area = (inter_x2 - inter_x1) * (inter_y2 - inter_y1);
                float area_i = (box_i.x2 - box_i.x1) * (box_i.y2 - box_i.y1);
                float area_j = (box_j.x2 - box_j.x1) * (box_j.y2 - box_j.y1);
                float union_area = area_i + area_j - inter_area;
                float iou = inter_area / union_area;

                if (iou > nms_iou_threshold_) {
                    suppressed[j] = true;
                }
            }
        }
    }
}

bool Yolov2CocoPipeline::postprocess(BufferSlot& buf, float fps) {
    Yolov2SpeBuffer& rb = get_spe_buf(buf);

    // Get output tensor (FP16)
    const auto& active_output_info = session_output_info_[current_session_idx_];
    if (active_output_info[0].type() != A3000_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
        std::cerr << "Only FP16 output is supported" << std::endl;
        return false;
    }

    const __fp16* output = reinterpret_cast<const __fp16*>(rb.output_data[current_session_idx_][0].va);

    // Step 1: Decode raw output to boxes
    decode_output(output, rb.decoded_boxes);

    // Step 2: Apply NMS
    apply_nms(rb.decoded_boxes, rb.final_boxes);

    // Step 3: Update performance tracking
    auto now_tp = std::chrono::steady_clock::now();
    if (!dram_sample_initialized_) {
        last_dram_sample_time_ = now_tp;
        dram_sample_initialized_ = true;
        MemoryInfo mem = get_memory_usage();
        cma_mb_ = mem.cma_mb;
        temperature_ = get_di1_temperature();
    } else {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - last_dram_sample_time_).count();
        if (ms >= 1000) {
            auto* cur_inf = get_current_inferencer();
            unsigned long long cur_read = cur_inf->get_dram_read_bytes();
            unsigned long long cur_write = cur_inf->get_dram_write_bytes();
            float seconds = ms / 1000.0f;
            dram_MBps_ = ((cur_read + cur_write) / seconds) / 1e6f;
            dram_MBpf_ = dram_MBps_ / fps;
            last_dram_sample_time_ = now_tp;
            cur_inf->reset_dram_counters();
            MemoryInfo mem = get_memory_usage();
            cma_mb_ = mem.cma_mb;
            temperature_ = get_di1_temperature();
        }
    }

    // Update per-model values
    per_model_inference_ms_[current_session_idx_] = (float)buf.network_ms;
    per_model_dram_MBps_[current_session_idx_] = dram_MBps_;
    per_model_dram_MBpf_[current_session_idx_] = dram_MBpf_;

    // Build info list for OSD display
    std::vector<InfoData> info_list;
    InputMode input_mode = config_->input_mode;

    if (input_mode == InputMode::CAMERA && info_display_config_.show_fps) {
        info_list.push_back({"", fps, "fps"});
    }

    if (inferencers_.size() > 1) {
        // Multi-model: show per-model info
        for (size_t i = 0; i < inferencers_.size(); ++i) {
            const std::string& name = model_names_[i];
            int color = (i == current_session_idx_) ? VGAUX_YELLOW : -1;
            if (info_display_config_.show_inference) {
                info_list.push_back({name + " inference", per_model_inference_ms_[i], "ms", 0, color});
            }
            if (info_display_config_.show_dram) {
                info_list.push_back({name + " DRAM", (float)(per_model_dram_MBps_[i] / 1000.0), "GBps", 2, color});
            }
            if (info_display_config_.show_dram_per_frame) {
                info_list.push_back({name + " DRAM", (float)per_model_dram_MBpf_[i], "MB/frame", 1, color});
            }
        }
    } else {
        // Single model
        if (info_display_config_.show_inference) {
            info_list.push_back({"inference", (float)buf.network_ms, "ms", 0});
        }
        if (info_display_config_.show_dram) {
            info_list.push_back({"DRAM access", (float)dram_MBps_ / 1000, "GBps", 2});
        }
        if (info_display_config_.show_dram_per_frame) {
            info_list.push_back({"DRAM access", (float)dram_MBpf_, "MB/frame", 1});
        }
    }

    if (info_display_config_.show_memory) {
        info_list.push_back({"MEM", (float)cma_mb_, "MB", 0});
    }
    if (info_display_config_.show_temperature) {
        info_list.push_back({"", (float)temperature_, "C", 0});
    }

    // Clear OSD and draw info
    osd_clear();
    draw_info(info_list, InfoPosition::RIGHT, 0);

    // Draw bounding boxes
    // Boxes are in model-input coordinates (416x416), letterboxed during preprocess
    // FIT_WITHIN reverses the letterbox to map back to source aspect ratio
    draw_output_bbox(width_, height_, buf.raw_frame.width, buf.raw_frame.height,
                     ScalingMode::FIT_WITHIN, rb.final_boxes, 
                     input_mode_to_string(input_mode), std::string(""));

    // Draw title
    if (info_display_config_.show_title) {
        std::string display_title = config_->title.empty() ? "YOLOv2-COCO Demo" : config_->title;
        if (inferencers_.size() > 1) {
            display_title += " [" + current_model_name_ + "]";
        }
        draw_title(display_title);
    }

    show_osd();
    return true;
}
