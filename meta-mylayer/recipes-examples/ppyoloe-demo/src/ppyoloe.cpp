/*
 * PP-YOLOE+_s Object Detection Application
 *
 * Derived from PaddleDetection / PP-YOLOE+ (https://github.com/PaddlePaddle/PaddleDetection)
 * Copyright (C) 2022 PaddlePaddle Authors. Apache License 2.0.
 *
 * Modifications Copyright (C) 2026 Digital Media Professionals Inc.
 */

#include "ppyoloe.hpp"
#include <fstream>
#include <iostream>
#include <cstring>
#include <cmath>
#include <chrono>
#include "vgaux.h"

namespace {

// Extract filename from full path (used as default display name).
std::string get_filename(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

// PP-YOLOE+ (PaddleDetection) normalization: normalized = pixel / 255.
// The PP-YOLOE deploy config uses NormalizeImage mean=[0,0,0] std=[1,1,1] with
// is_scale (i.e. just /255) and RGB channel order. The A3000 HW preprocessor emits
// RGB888 planar output, which is exactly the order PP-YOLOE expects, so NO R/B swap.
// Building the LUT as (pixel - 0) / 255 in RGB plane order gives x/255 per channel.
//                                    R        G        B
const float PPYOLOE_MEAN_RGB[3] = {  0.0f,   0.0f,   0.0f};
const float PPYOLOE_STD_RGB[3]  = {255.0f, 255.0f, 255.0f};

// PP-YOLOE is trained on RGB and the HW preproc already emits RGB planar, so keep
// the planes as-is (no swap).
static const bool SWAP_RB_PLANES = false;

}  // namespace

PpyoloePipeline::PpyoloePipeline(const PpyoloeConfig& config)
    : InferencePipeline<PpyoloeSpeBuffer, PpyoloeConfig>(config)
{
    confidence_threshold_ = config.confidence_threshold;
    iou_threshold_ = config.iou_threshold;
    detect_limits_ = 100;

    info_display_config_ = config.info_display_config;
    current_session_idx_ = 0;
    session_switch_interval_sec_ = config.session_switch_interval;
    last_session_switch_time_ = std::chrono::steady_clock::now();

    init_memory_baseline();
    if (!a3000::a3000_inferencer::initialize()) {
        std::cerr << "Failed to initialize a3000 inferencer" << std::endl;
        exit(1);
    }

    // Collect all model paths:
    // Priority 1: --nb flags (one or more models)
    // Priority 2: positional arg (single model)
    std::vector<std::string> models_to_load;
    if (!config.model_paths.empty()) {
        models_to_load = config.model_paths;
    } else if (!config.model_path.empty()) {
        models_to_load.push_back(config.model_path);
    } else {
        std::cerr << "ERROR: No model path specified" << std::endl;
        std::cerr << "Use: ppyoloe model.bin  or  ppyoloe --nb model1.bin --nb model2.bin" << std::endl;
        exit(1);
    }

    // Initialize all inferencer sessions.
    for (size_t i = 0; i < models_to_load.size(); ++i) {
        const auto& model_path = models_to_load[i];
        auto inf = std::make_unique<a3000::a3000_inferencer>();
        if (!inf->inference_session(model_path.c_str())) {
            std::cerr << "Failed to load model " << i << " (" << model_path << "): "
                      << inf->get_last_error_message() << std::endl;
            exit(1);
        }
        inf->reset_dram_counters();
        // Use display name if provided, otherwise use filename.
        if (i < config.model_display_names.size() && !config.model_display_names[i].empty()) {
            model_names_.push_back(config.model_display_names[i]);
        } else {
            model_names_.push_back(get_filename(model_path));
        }
        inferencers_.push_back(std::move(inf));
    }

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

    // Get input/output info from first session (all models share the same layout).
    input_info_  = session_input_info_[0];
    output_info_ = session_output_info_[0];
    if (input_info_.empty() || output_info_.empty()) {
        std::cerr << "ERROR: input/output info is empty!" << std::endl;
        exit(1);
    }

    title_str_ = config.title.empty() ? "PP-YOLOE+_s Demo" : config.title;

    auto shape = input_info_[0].shapes();
    if (shape.size() < 4) {
        std::cerr << "ERROR: Model input tensor shape is invalid. Shape size: " << shape.size() << std::endl;
        exit(1);
    }
#if INPUT_HWC
    channels_ = shape[3];
    height_   = shape[1];
    width_    = shape[2];
#else
    channels_ = shape[1];
    height_   = shape[2];
    width_    = shape[3];
#endif
    if (channels_ <= 0 || height_ <= 0 || width_ <= 0) {
        std::cerr << "ERROR: Invalid input tensor dimensions: channels=" << channels_
                  << ", height=" << height_ << ", width=" << width_ << std::endl;
        exit(1);
    }
    input_bytes_ = input_info_[0].bytes();

    // Resolve the two output tensors (boxes [1,N,4] and scores [1,N,num_classes])
    // from their shapes so we are robust to node ordering and to the layout
    // (row-major [1,N,K] vs channel-major [1,K,N]).
    std::cout << "Model has " << output_info_.size() << " output(s)" << std::endl;
    for (size_t i = 0; i < output_info_.size(); ++i) {
        auto os = output_info_[i].shapes();
        std::cout << "  output[" << i << "] shape = [";
        for (size_t j = 0; j < os.size(); ++j) std::cout << os[j] << (j + 1 < os.size() ? "," : "");
        std::cout << "]" << std::endl;

        if (os.size() < 3) continue;
        int d1 = os[os.size() - 2];
        int d2 = os[os.size() - 1];
        // boxes: one dim == 4
        if (d2 == 4 && boxes_idx_ < 0) {
            boxes_idx_ = (int)i;
            num_boxes_ = d1;
            boxes_channel_major_ = false;
        } else if (d1 == 4 && boxes_idx_ < 0) {
            boxes_idx_ = (int)i;
            num_boxes_ = d2;
            boxes_channel_major_ = true;
        } else if (scores_idx_ < 0) {
            // scores: the other tensor; its "class" dim is the one that is not num_boxes_
            scores_idx_ = (int)i;
        }
    }
    // Second pass: now that num_boxes_ is known, resolve the scores layout.
    if (scores_idx_ >= 0) {
        auto ss = output_info_[scores_idx_].shapes();
        int d1 = ss[ss.size() - 2];
        int d2 = ss[ss.size() - 1];
        if (d1 == num_boxes_) {            // [1, N, C]
            scores_channel_major_ = false;
            num_classes_ = d2;
        } else if (d2 == num_boxes_) {     // [1, C, N]
            scores_channel_major_ = true;
            num_classes_ = d1;
        } else {                            // fall back to the larger dim being N
            scores_channel_major_ = (d1 > d2);
            num_classes_ = scores_channel_major_ ? d1 : d2;
        }
    }

    if (boxes_idx_ < 0 || scores_idx_ < 0) {
        std::cerr << "ERROR: could not identify boxes/scores outputs (need a [.,4] and a [.,classes] tensor)." << std::endl;
        exit(1);
    }
    std::cout << "boxes_idx=" << boxes_idx_ << " (channel_major=" << boxes_channel_major_ << ")"
              << ", scores_idx=" << scores_idx_ << " (channel_major=" << scores_channel_major_ << ")"
              << ", num_boxes=" << num_boxes_ << ", num_classes=" << num_classes_ << std::endl;

    // Build per-channel normalization LUTs in RGB plane order (PP-YOLOE is RGB). Each
    // LUT maps an 8-bit pixel value to its fp16 normalized value (stored as raw uint16_t).
    static uint16_t lut[3][256];
    const uint16_t* premade[3] = {lut[0], lut[1], lut[2]};
    for (int c = 0; c < 3; ++c) {
        for (int v = 0; v < 256; ++v) {
            __fp16 nv = (__fp16)(((float)v - PPYOLOE_MEAN_RGB[c]) / PPYOLOE_STD_RGB[c]);
            std::memcpy(&lut[c][v], &nv, sizeof(uint16_t));
        }
    }
    if (di1media::prepare_normalize_lookup_table(norm_table_, premade) < 0) {
        std::cerr << "Failed to prepare normalization lookup table" << std::endl;
        exit(1);
    }

    // Allocate input + per-output external memory for every buffer slot, for
    // every session. Each session gets its own memory registration.
    const size_t num_out = output_info_.size();
    for (auto& buf : buffers_) {
        PpyoloeSpeBuffer& rb = get_spe_buf(*buf);

        rb.input_data.resize(inferencers_.size());
        rb.in_external_mem.resize(inferencers_.size());
        rb.output_data.resize(inferencers_.size());
        rb.out_external_mem.resize(inferencers_.size());

        for (size_t sess_idx = 0; sess_idx < inferencers_.size(); ++sess_idx) {
            // Input node(s).
            rb.input_data[sess_idx].resize(PPYOLOE_EXT_IN_COUNT);
            rb.in_external_mem[sess_idx].resize(PPYOLOE_EXT_IN_COUNT);
            for (int i = 0; i < PPYOLOE_EXT_IN_COUNT; ++i) {
                rb.input_data[sess_idx][i].alloc(input_bytes_);
                rb.in_external_mem[sess_idx][i] = inferencers_[sess_idx]->register_external_memory(
                    &session_input_info_[sess_idx][i],
                    (uint8_t*)rb.input_data[sess_idx][i].va,
                    rb.input_data[sess_idx][i].pa,
                    (long int)rb.input_data[sess_idx][i].size);
            }

            // Output nodes (boxes + scores).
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

    // Set initial model name and per-model tracking.
    current_model_name_ = model_names_[0];
    per_model_inference_ms_.resize(inferencers_.size(), 0.0f);
    per_model_dram_MBps_.resize(inferencers_.size(), 0.0);
    per_model_dram_MBpf_.resize(inferencers_.size(), 0.0);
}

PpyoloePipeline::~PpyoloePipeline() {
    for (auto& buf : buffers_) {
        PpyoloeSpeBuffer& rb = get_spe_buf(*buf);
        for (size_t sess_idx = 0; sess_idx < rb.input_data.size(); ++sess_idx) {
            for (auto& m : rb.input_data[sess_idx])  m.free();
        }
        for (size_t sess_idx = 0; sess_idx < rb.output_data.size(); ++sess_idx) {
            for (auto& m : rb.output_data[sess_idx]) m.free();
        }
    }
    di1media::free_normalize_lookup_table(norm_table_);
    for (auto& inf : inferencers_) {
        if (inf) inf->finalize();
    }
}

a3000::a3000_inferencer* PpyoloePipeline::get_current_inferencer() {
    if (current_session_idx_ >= inferencers_.size()) {
        current_session_idx_ = 0;
    }
    return inferencers_[current_session_idx_].get();
}

void PpyoloePipeline::update_session_if_needed() {
    if (inferencers_.size() <= 1) {
        return;  // No switching needed for single model.
    }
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

bool PpyoloePipeline::preprocess(BufferSlot& buf) {
    // Switch session at frame boundary so preprocess/run/postprocess use same session.
    update_session_if_needed();

    PpyoloeSpeBuffer& rb = get_spe_buf(buf);

    // The A3000 HW preproc emits RGB888 planar output, which is exactly what
    // PP-YOLOE (RGB) expects, so no plane swap is needed.
    di1media::Image rgb_data;
    rgb_data.width  = width_;
    rgb_data.height = height_;
    rgb_data.fmt    = di1media::VIDEO_FMT_RGB888_PLANE;
    rgb_data.va   = rb.input_data[current_session_idx_][PPYOLOE_EXT_IN_IMAGE].va;
    rgb_data.pa   = rb.input_data[current_session_idx_][PPYOLOE_EXT_IN_IMAGE].pa;
    rgb_data.size = rb.input_data[current_session_idx_][PPYOLOE_EXT_IN_IMAGE].size;

    // PP-YOLOE's native preprocessing is a plain stretch (keep_ratio=False), but the
    // A3000 HW preprocessor only supports aspect-preserving resize+pad (stretch of a
    // non-square source fails with iCatCvNetworkTensorPreProc ret=0x4). So we letterbox
    // (keep_aspect=true) and undo it with FIT_WITHIN when drawing boxes. This keeps the
    // OSD at the source's natural aspect ratio and works for arbitrary input sizes.
    int aspect_changed = di1media::image_preproc(&rgb_data, &buf.ica1_frame, true, norm_table_);
    if (0 > aspect_changed) {
        std::cerr << "Failed to preprocess image to " << width_ << " x " << height_ << std::endl;
        return false;
    }

    // Swap the R and B planes so plane0=B, plane2=R (BGR planar) for the model.
    if (SWAP_RB_PLANES) {
        const size_t plane_bytes = (size_t)width_ * height_ * sizeof(__fp16);
        uint8_t* base = (uint8_t*)rb.input_data[current_session_idx_][PPYOLOE_EXT_IN_IMAGE].va;
        std::vector<uint8_t> tmp(plane_bytes);
        std::memcpy(tmp.data(),            base,                  plane_bytes);  // R
        std::memcpy(base,                  base + 2 * plane_bytes, plane_bytes); // B -> plane0
        std::memcpy(base + 2 * plane_bytes, tmp.data(),           plane_bytes);  // R -> plane2
    }

    return true;
}

bool PpyoloePipeline::run_inference(BufferSlot& buf) {
    PpyoloeSpeBuffer& rb = get_spe_buf(buf);

    auto& active_input_info  = session_input_info_[current_session_idx_];
    auto& active_output_info = session_output_info_[current_session_idx_];
    active_input_info[0].switch_mem(rb.in_external_mem[current_session_idx_][PPYOLOE_EXT_IN_IMAGE]);
    for (size_t i = 0; i < active_output_info.size(); ++i) {
        active_output_info[i].switch_mem(rb.out_external_mem[current_session_idx_][i]);
    }

    auto* current_inf = get_current_inferencer();
    bool status = current_inf->run(active_input_info, active_output_info);
    if (!status) {
        std::cerr << "ERROR: Inference failed!" << std::endl;
        return false;
    }
    return true;
}

static bool print_output = false;

std::string PpyoloePipeline::parse_output(PpyoloeSpeBuffer& rb) {
    const auto& active_output_info = session_output_info_[current_session_idx_];
    if (active_output_info[boxes_idx_].type() != A3000_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 ||
        active_output_info[scores_idx_].type() != A3000_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
        std::cerr << "only FP16 outputs are supported." << std::endl;
        return "invalid";
    }

    const __fp16* boxes  = reinterpret_cast<const __fp16*>(rb.output_data[current_session_idx_][boxes_idx_].va);
    const __fp16* scores = reinterpret_cast<const __fp16*>(rb.output_data[current_session_idx_][scores_idx_].va);
    const int N = num_boxes_;
    const int C = num_classes_;

    // Accessors that hide the row-major vs channel-major layout.
    auto box_at = [&](int i, int k) -> float {
        return boxes_channel_major_ ? (float)boxes[k * N + i] : (float)boxes[i * 4 + k];
    };
    auto score_at = [&](int i, int c) -> float {
        return scores_channel_major_ ? (float)scores[c * N + i] : (float)scores[i * C + c];
    };

    std::vector<BoundingBox> candidates;
    candidates.reserve(256);

    // PP-YOLOE has no objectness gate (unlike YOLOv2), so per-box argmax must read all
    // N*C scores. The access order is what matters: scores are channel-major [C][N], so
    // scanning each class row contiguously keeps reads sequential. A per-box scan
    // (scores[c*N+i] with c innermost) strides N*sizeof(fp16)=16 KB apart, missing cache
    // (and NPU output memory is often uncached) on every read -> that alone was ~100+ ms.
    auto emit = [&](int i, int label, float sc) {
        // PP-YOLOE+_s ONNX has decode baked in: boxes are xyxy in model-input scale.
        BoundingBox b;
        b.two_corners.x1 = box_at(i, 0);
        b.two_corners.y1 = box_at(i, 1);
        b.two_corners.x2 = box_at(i, 2);
        b.two_corners.y2 = box_at(i, 3);
        b.detectType = DetectionType2Corners;
        b.score = sc;
        b.label = label;
        candidates.push_back(b);
    };

    if (scores_channel_major_) {
        best_score_.assign(N, 0.0f);
        best_class_.assign(N, -1);
        for (int c = 0; c < C; ++c) {
            const __fp16* srow = scores + (size_t)c * N;   // contiguous class row
            for (int i = 0; i < N; ++i) {
                float s = (float)srow[i];
                if (s > best_score_[i]) { best_score_[i] = s; best_class_[i] = c; }
            }
        }
        for (int i = 0; i < N; ++i) {
            if (best_class_[i] >= 0 && best_score_[i] >= confidence_threshold_)
                emit(i, best_class_[i], best_score_[i]);
        }
    } else {
        // Row-major [N][C]: a per-box scan is already sequential.
        for (int i = 0; i < N; ++i) {
            int best_c = -1;
            float best_s = 0.0f;
            for (int c = 0; c < C; ++c) {
                float s = score_at(i, c);
                if (s > best_s) { best_s = s; best_c = c; }
            }
            if (best_c >= 0 && best_s >= confidence_threshold_) emit(i, best_c, best_s);
        }
    }

    apply_nms(candidates, iou_threshold_, DetectionType2Corners, detect_limits_);
    rb.boxes = std::move(candidates);

    if (print_output) {
        std::cout << "buf index=" << rb.idx.load() % 3 << " -> " << rb.boxes.size() << " boxes" << std::endl;
        for (const auto& box : rb.boxes) {
            std::cout << "  x1=" << box.two_corners.x1 << ", y1=" << box.two_corners.y1
                      << ", x2=" << box.two_corners.x2 << ", y2=" << box.two_corners.y2
                      << ", conf=" << (int)(box.score * 100) << "%, class=" << box.label << std::endl;
        }
    }

    return std::to_string(rb.boxes.size()) + " objects detected";
}

bool PpyoloePipeline::postprocess(BufferSlot& buf, float fps) {
    PpyoloeSpeBuffer& rb = get_spe_buf(buf);
    buf.label = parse_output(rb);
    InputMode input_mode = config_->input_mode;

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

    // Update per-model values for the current session.
    per_model_inference_ms_[current_session_idx_] = (float)buf.network_ms;
    per_model_dram_MBps_[current_session_idx_] = dram_MBps_;
    per_model_dram_MBpf_[current_session_idx_] = dram_MBpf_;

    std::vector<InfoData> info_list;
    if (input_mode == InputMode::CAMERA && info_display_config_.show_fps) {
        info_list.push_back({"", fps, "fps"});
    }

    if (inferencers_.size() > 1) {
        // Multi-model: show per-model inference and DRAM info, highlighting the active one.
        for (size_t i = 0; i < inferencers_.size(); ++i) {
            const std::string& name = model_names_[i];
            int color = (i == current_session_idx_) ? VGAUX_YELLOW : -1;
            if (info_display_config_.show_inference) {
                info_list.push_back({name + " inference", per_model_inference_ms_[i], "ms", 0, color});
            }
            if (info_display_config_.show_dram) {
                info_list.push_back({name + " DRAM access", (float)(per_model_dram_MBps_[i] / 1000.0), "GBps", 2, color});
            }
            if (info_display_config_.show_dram_per_frame) {
                info_list.push_back({name + " DRAM access", (float)per_model_dram_MBpf_[i], "MB/frame", 1, color});
            }
        }
    } else {
        // Single model: original behavior.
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
        info_list.push_back({"MEM footprint", (float)cma_mb_, "MB", 0});
    }
    if (info_display_config_.show_temperature) {
        info_list.push_back({"", (float)temperature_, "C", 0});
    }

    osd_clear();
    draw_info(info_list, InfoPosition::RIGHT, 0);
    // boxes are in model-input (640x640) coordinates. We letterbox during preprocessing
    // (HW constraint), so FIT_WITHIN reverses the letterbox (uniform scale + padding
    // offset) to map boxes back onto the natural-aspect source. Empty fixed_label -> COCO names.
    draw_output_bbox(width_, height_, buf.raw_frame.width, buf.raw_frame.height,
                     ScalingMode::FIT_WITHIN, rb.boxes, input_mode_to_string(input_mode), std::string(""));

    if (info_display_config_.show_title) {
        std::string display_title = title_str_;
        if (inferencers_.size() > 1) {
            display_title += " [" + current_model_name_ + "]";
        }
        draw_title(display_title);
    }

    show_osd();
    return true;
}
