/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#include "inference_common.hpp"
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <iostream>
#include <dirent.h>
#include <sys/stat.h>
#include <functional>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <string>
#include <fstream>
#include <tuple>
#include <cstring>
#include <cstdlib>
#include <stdexcept>
#include <algorithm>
#include <numeric>
#include "time_logger.hpp"
#include <signal.h>

#define FB_WIDTH    1920
#define FB_HEIGHT   1080

InferencePipelineBase::InferencePipelineBase(int num_buffers, InputMode input_mode)
    // Image mode always runs run_pipeline_single_thread(), which only ever touches buffers_[0]
    : num_buffers_(input_mode == InputMode::IMAGE ? 1 : num_buffers) {
    di1media::video_mem_init();
    if (input_mode == InputMode::CAMERA || input_mode == InputMode::CAMERA_LIVE) {
        fb_width_ = (FB_WIDTH + 31) & ~31; // Align to 32 pixels for safety
        fb_height_ = (FB_HEIGHT + 15) & ~15; // Align to 16 pixels (ISP restriction)
    } else {
        fb_width_ = FB_WIDTH;
        fb_height_ = FB_HEIGHT;
    }
    frame_buffer_ = new DrmPlaneSurface();
    if (frame_buffer_->init(DrmPlaneSurface::PRIMARY, fb_width_, fb_height_, V4L2_PIX_FMT_ICA1) != 0) {
        delete frame_buffer_;
        frame_buffer_ = nullptr;
        di1media::video_mem_terminate();
        throw std::runtime_error("Primary framebuffer init failed (" + std::to_string(fb_width_) +
                                  "x" + std::to_string(fb_height_) + ")");
    }
    
    // So drawing code (utils.cpp) can route original-image-space -> OSD-space coordinates
    set_primary_framebuffer_size(fb_width_, fb_height_);
}

bool InferencePipelineBase::prepare_ica1_frame(BufferSlot& buf) {
    // If the raw frame is already in ICA1 format, we can just alias it directly
    if (buf.raw_frame.fmt == di1media::VIDEO_FMT_ICA1) {
        if (buf.ica1_frame.allocated) {
            buf.ica1_frame.free();
        }
        buf.ica1_frame = buf.raw_frame;
        buf.ica1_frame.allocated = 0; // non-owning view; raw_frame remains the sole owner
        return true;
    }
    if (buf.raw_frame.fmt != di1media::VIDEO_FMT_YUYV422) {
        std::cerr << "Input image format not supported. Supported formats: ICA1, YUYV422. Current: " << buf.raw_frame.fmt << std::endl;
        return false;
    }

    // Ensure the conversion scratch buffer and ICA1 buffer are allocated and sized correctly
    if (!buf.ica1_conv_scratch.allocated || buf.ica1_conv_scratch.width != buf.raw_frame.width || buf.ica1_conv_scratch.height != buf.raw_frame.height) {
        if (0 != buf.ica1_conv_scratch.alloc(buf.raw_frame.width, buf.raw_frame.height, di1media::VIDEO_FMT_YUV422)) {
            std::cerr << "Failed to allocate conversion scratch buffer " << buf.raw_frame.width << "x" << buf.raw_frame.height << std::endl;
            return false;
        }
    }
    if (!buf.ica1_frame.allocated || buf.ica1_frame.width != buf.raw_frame.width || buf.ica1_frame.height != buf.raw_frame.height) {
        if (0 != buf.ica1_frame.alloc(buf.raw_frame.width, buf.raw_frame.height, di1media::VIDEO_FMT_ICA1)) {
            std::cerr << "Failed to allocate ICA1 conversion buffer " << buf.raw_frame.width << "x" << buf.raw_frame.height << std::endl;
            return false;
        }
    }
    if (0 != di1media::image_convert(&buf.ica1_conv_scratch, &buf.raw_frame)) {
        std::cerr << "Failed to convert frame to YUV422" << std::endl;
        return false;
    }
    if (0 != di1media::image_convert(&buf.ica1_frame, &buf.ica1_conv_scratch)) {
        std::cerr << "Failed to convert frame to ICA1" << std::endl;
        return false;
    }
    return true;
}

bool InferencePipelineBase::copy_buffer_to_frame_buffer(BufferSlot& ica1_buf) {
    void* fb_va = frame_buffer_->va();
    di1media::paddr_t fb_pa = frame_buffer_->pa();
    if (fb_va == nullptr || fb_pa == 0) {
        std::cerr << "[DISPLAY] Invalid framebuffer address" << std::endl;
        return false;
    }

    // buf.ica1_frame is always ICA1 (see prepare_ica1_frame()) for every input mode
    di1media::Image& src = ica1_buf.ica1_frame;
    const size_t frame_bytes = static_cast<size_t>(di1media::video_mem_size(src.width, src.height, src.fmt));
    const size_t fb_bytes = static_cast<size_t>(di1media::video_mem_size(fb_width_, fb_height_, di1media::VIDEO_FMT_ICA1));
    const size_t copy_bytes = std::min(fb_bytes, frame_bytes);

    if (copy_bytes == 0) {
        std::cerr << "[DISPLAY] Nothing to copy to display buffer" << std::endl;
        return false;
    }

    // Non-owning view over the framebuffer's own memory; real allocation size
    // (not a geometry-derived estimate) so downstream copies never overrun it.
    di1media::Image fb_image(fb_width_, fb_height_, fb_pa, static_cast<uint8_t*>(fb_va),
                              di1media::VIDEO_FMT_ICA1, frame_buffer_->size());

    // Size mismatch: resize (keep-aspect) instead of a raw copy, which would misalign scanlines.
    if (src.width != fb_width_ || src.height != fb_height_) {
        if (src.pa == 0) {
            std::cerr << "[DISPLAY] Raw frame has no accessible memory" << std::endl;
            return false;
        }
        int ret = di1media::image_resize_keepaspect(&fb_image, &src);
        if (ret != 0) {
            std::cerr << "[DISPLAY] image_resize_keepaspect failed, ret=" << ret << std::endl;
            return false;
        }
        return true;
    }

    // Copy between physical address buffer
    if (src.pa != 0 && fb_pa != 0) {
        int ret = di1media::image_copy(&fb_image, &src);
        if (ret != 0) {
            std::cerr << "[DISPLAY] image_copy failed, ret=" << ret << std::endl;
            return false;
        }
        return true;
    }

    // Copy between virtual address buffer
    if (src.va != nullptr && fb_va != nullptr) {
        std::memcpy(fb_va, src.va, copy_bytes);
        MEM_SYNC_BARRIER;
        return true;
    }

    std::cerr << "[DISPLAY] Raw frame has no accessible memory" << std::endl;
    return false;
}

InferencePipelineBase::~InferencePipelineBase() {
    delete frame_buffer_;
    di1media::video_mem_terminate();
    if (handle_) {
        video_capture_cleanup(handle_);
        handle_ = NULL;
    }
}

// Generic pipeline runner
int InferencePipelineBase::run_pipeline(std::function<bool(di1media::Image&, video_frame_t&, std::string&)> get_next_frame, InputMode input_mode) {
    static std::atomic<bool> g_sigint{false};
    struct sigaction sa{};
    sa.sa_handler = [](int){ g_sigint.store(true); };
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    std::mutex mtx;
    std::condition_variable cv_pre, cv_inf, cv_post;
    std::atomic<bool> running{true};
    std::atomic<bool> preprocess_done{false};
    std::atomic<bool> inference_done{false};
    std::atomic<int> pipeline_error{0};
    std::atomic<int> pre_idx{0}, inf_idx{0}, post_idx{0};
    std::atomic<int> image_counter{0};
    int total_images = 0;
    bool count_total = true;
    // bool is_first = true;
    // Use TimeLogger for timing aggregation
    TimeLogger time_logger(config_->fixed_fps);
    time_logger.start();

    // Preprocess thread
    auto preprocess_thread = [&]() {
        while (running.load()) {
            std::unique_lock<std::mutex> lock(mtx);
            int idx = pre_idx.load() % num_buffers_;
            BufferSlot& buf = *buffers_[idx];
            cv_pre.wait_for(lock, std::chrono::milliseconds(100), [&]{
                return (buf.state.load() == IDLE && running.load()) || g_sigint.load();
            });
            if (g_sigint.load()) { running.store(false); break; }
            auto t0 = std::chrono::high_resolution_clock::now();
            if (!running.load()) break;
            if (buf.state.load() != IDLE) {
                continue;
            }
            if (input_mode == InputMode::CAMERA && config_->num_frames > 0) {
                if (pre_idx.load() > config_->num_frames) {
                    running.store(false); 
                    break;
                }
            }
            buf.state.store(PREPROCESSING);
            buf.idx.store(pre_idx.load());
            lock.unlock();

            std::string frame_id;
                if (!get_next_frame(buf.raw_frame, buf.frame, frame_id)) {
                running.store(false);
                cv_inf.notify_all();
                cv_post.notify_all();
                break;
            }

            auto t6 = std::chrono::high_resolution_clock::now();
            buf.cap_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t6 - t0).count();
            if (count_total) { total_images++; }
            buf.input_path = frame_id; // Set input_path for later use
            bool loaded = prepare_ica1_frame(buf) && preprocess(buf);
            if (!loaded) {
                std::cerr << "Failed to preprocess frame." << std::endl;
                break;
            }
            buf.label = frame_id;
            {
                // std::lock_guard<std::mutex> lock(mtx);
                buf.state.store(READY_FOR_INFERENCE);
                pre_idx.fetch_add(1);
            }
            auto t1 = std::chrono::high_resolution_clock::now();
            buf.preprocess_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t6).count();
            cv_inf.notify_one();
        }
        preprocess_done.store(true);
        cv_inf.notify_all();
        cv_post.notify_all();
        std::cout << "[Thread] Preprocess thread exiting" << std::endl;
    };

    // Inference thread
    auto inference_thread = [&]() {
        int consecutive_failures = 0;
        const int max_consecutive_failures = 5;
        while (running.load() || !preprocess_done.load()) {
            std::unique_lock<std::mutex> lock(mtx);
            int idx = inf_idx.load() % num_buffers_;
            BufferSlot& buf = *buffers_[idx];
            cv_inf.wait_for(lock, std::chrono::milliseconds(100), [&]{
                return (buf.state.load() == READY_FOR_INFERENCE && buf.idx.load() == inf_idx.load()) || (!running.load() && preprocess_done.load()) || g_sigint.load();
            });
            if (g_sigint.load()) { running.store(false); }
            if (!running.load() && preprocess_done.load() && buf.state.load() != READY_FOR_INFERENCE) break;
            auto t2 = std::chrono::high_resolution_clock::now();
            if (buf.state.load() != READY_FOR_INFERENCE) {
                continue;
            }
            if (buf.idx.load() != inf_idx.load()) {
                continue;
            }
            buf.state.store(INFERENCING);
            lock.unlock();

            if (!run_inference(buf)) {
                consecutive_failures++;
                buf.inference_ok = false;
                std::cerr << "[Thread] Inference failed (" << consecutive_failures << "/" << max_consecutive_failures << "), skipping frame." << std::endl;
                if (consecutive_failures >= max_consecutive_failures) {
                    std::cerr << "[Thread] Too many consecutive inference failures, stopping pipeline." << std::endl;
                    pipeline_error.store(-1);
                    running.store(false);
                    cv_post.notify_all();
                    cv_pre.notify_all();
                    break;
                }
            } else {
                consecutive_failures = 0;
                buf.inference_ok = true;
            }
            {
                // std::lock_guard<std::mutex> lock(mtx);
                buf.state.store(READY_FOR_POSTPROCESS);
                inf_idx.fetch_add(1);
            }
            auto t3 = std::chrono::high_resolution_clock::now();
            buf.network_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();
            cv_post.notify_one();
        }
        inference_done.store(true);
        cv_post.notify_all();
        std::cout << "[Thread] Inference thread exiting" << std::endl;
    };

    // Postprocess thread
    auto postprocess_thread = [&]() {
        int processed = 0;
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof(cwd)) != nullptr) {
            std::cout << "Current directory: " << cwd << std::endl;
        } else {
            std::cerr << "Failed to get current directory." << std::endl;
        }

        if (osd_initialize(config_->osd_width, config_->osd_height) != 0) {
            std::cerr << "Failed to initialize OSD." << std::endl;
            pipeline_error.store(-1);
            running.store(false);
            cv_pre.notify_all();
            cv_inf.notify_all();
            return;
        }
        while (running.load() || !inference_done.load()) {
            std::unique_lock<std::mutex> lock(mtx);
            int idx = post_idx.load() % num_buffers_;
            BufferSlot& buf = *buffers_[idx];
            cv_post.wait_for(lock, std::chrono::milliseconds(100), [&]{
                return (buf.state.load() == READY_FOR_POSTPROCESS && buf.idx.load() == post_idx.load()) || (!running.load() && inference_done.load()) || g_sigint.load();
            });
            if (g_sigint.load()) { running.store(false); }
            if (!running.load() && inference_done.load() && buf.state.load() != READY_FOR_POSTPROCESS) break;
            auto t4 = std::chrono::high_resolution_clock::now();
            if (buf.state.load() != READY_FOR_POSTPROCESS) {
                continue;
            }
            if (buf.idx.load() != post_idx.load()) {
                continue;
            }
            buf.state.store(POSTPROCESSING);
            lock.unlock();

            bool flg_osd = false;
            bool flg_primary = false;

            if (buf.inference_ok) {
                postprocess(buf, time_logger.getFPS());
                flg_osd = true;
            } else {
                std::cerr << "[Thread] Skipping postprocess for failed frame " << buf.idx.load() << std::endl;
            }

            if (input_mode == InputMode::CAMERA) {
                flg_primary = copy_buffer_to_frame_buffer(buf);

                video_capture_release_frame(handle_, &buf.frame);

                /* FPS measurement and FPS limiting if enabled */
                time_logger.updateFPS();

            } 
            // Image mode
            else if (!buf.input_path.empty()) {
                flg_primary = copy_buffer_to_frame_buffer(buf);

                sleep(3); // Sleep to allow OSD to render
                buf.raw_frame.free();
            }

            commit_planes(flg_primary, flg_osd, frame_buffer_);

            auto t5 = std::chrono::high_resolution_clock::now();
            buf.postprocess_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t5 - t4).count();
            // std::cout << "Preprocess time: " << buf.preprocess_ms << " ms\n"
            //           << "Network (inference) time: " << buf.network_ms << " ms\n"
            //           << "Postprocess time: " << buf.postprocess_ms << " ms" << std::endl;
            // std::cout << "--------------------------------" << std::endl;
            // Log timing information
            if (!config_->debug_dir.empty()) {
                time_logger.addTiming(buf.input_path.empty() ? std::to_string(buf.idx.load()) : buf.input_path, buf.preprocess_ms, buf.network_ms, buf.postprocess_ms);
            }
            {
                // std::lock_guard<std::mutex> lock(mtx);
                buf.state.store(IDLE);
                post_idx.fetch_add(1);
            }
            cv_pre.notify_one();
            processed++;
        }
        // Finalize OSD
        deinit_osd();
        std::cout << "[Thread] Postprocess thread exiting" << std::endl;
    };

    std::thread t_pre(preprocess_thread);
    std::thread t_inf(inference_thread);
    std::thread t_post(postprocess_thread);

    t_pre.join();
    t_inf.join();
    t_post.join();

    // --- Aggregate and export timings (folder mode only) ---
    // Export timing information
    if (!config_->debug_dir.empty()) {
        time_logger.report();
        std::string timing_path = config_->debug_dir;
        if (timing_path.back() != '/')
            timing_path += '/';
        timing_path += "timings_multi_thread.txt";
        time_logger.export_to(timing_path);
        std::cout << "Timing details exported to: " << timing_path << std::endl;
    }
    return pipeline_error.load();
}

// Single-threaded pipeline runner
int InferencePipelineBase::run_pipeline_single_thread(std::function<bool(di1media::Image&, video_frame_t&, std::string&)> get_next_frame, InputMode input_mode) {
    static std::atomic<bool> g_sigint{false};
    struct sigaction sa{};
    sa.sa_handler = [](int){ g_sigint.store(true); };
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    TimeLogger time_logger(config_->fixed_fps);
    
    int processed = 0;
    int frame_idx = 0;
    int pipeline_error = 0;
    
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) != nullptr) {
        std::cout << "Current directory: " << cwd << std::endl;
    } else {
        std::cerr << "Failed to get current directory." << std::endl;
    }

    // Use only the first buffer for single-threaded processing
    BufferSlot& buf = *buffers_[0];

    /* Start the time logger */
    time_logger.start();

    if (osd_initialize(config_->osd_width, config_->osd_height) != 0) {
        std::cerr << "Failed to initialize OSD." << std::endl;
        return -1;
    }

    bool flg_osd = true;
    bool flg_primary = false;
    bool flg_ini = false;
    while (true) {
        if (g_sigint.load()) {
            break;
        }

        // Check frame limit for camera mode
        if (input_mode == InputMode::CAMERA && config_->num_frames > 0) {
            if (frame_idx >= config_->num_frames) {
                break;
            }
        }
        
        buf.idx.store(frame_idx);
        
        // ===== PREPROCESS PHASE =====
        auto t0 = std::chrono::high_resolution_clock::now();
        
        std::string frame_id;
        if (!get_next_frame(buf.raw_frame, buf.frame, frame_id)) {
            break; // No more frames
        }
        
        auto t6 = std::chrono::high_resolution_clock::now();
        buf.cap_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t6 - t0).count();
        
        buf.input_path = frame_id;
        bool loaded = prepare_ica1_frame(buf) && preprocess(buf);
        if (!loaded) {
            std::cerr << "Failed to preprocess frame." << std::endl;
            if (input_mode == InputMode::CAMERA) {
                video_capture_release_frame(handle_, &buf.frame);
            } else if (!buf.input_path.empty()) {
                buf.raw_frame.free();
            }
            break;
        }
        buf.label = frame_id;

        auto t1 = std::chrono::high_resolution_clock::now();
        buf.preprocess_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t6).count();

        // ===== INFERENCE PHASE =====
        auto t2 = std::chrono::high_resolution_clock::now();

        bool inference_ok = run_inference(buf);
        if (!inference_ok) {
            std::cerr << "Inference failed, skipping frame " << frame_idx << std::endl;
            pipeline_error = -1;
        }

        auto t3 = std::chrono::high_resolution_clock::now();
        buf.network_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();

        // ===== POSTPROCESS PHASE =====
        // Matches the threaded pipeline's ordering: postprocess (which may
        // itself paint into buf.ica1_frame, not just draw OSD) runs before
        // copy_buffer_to_frame_buffer, so any such pixel writes are captured.
        auto t4 = std::chrono::high_resolution_clock::now();

        if (inference_ok) {
            postprocess(buf, time_logger.getFPS());
        }

        flg_primary = inference_ok && copy_buffer_to_frame_buffer(buf);

        if (flg_primary) {
            if (input_mode == InputMode::IMAGE && !config_->dump_dir.empty()) {
                std::string base_filename = frame_id.substr(frame_id.find_last_of("/\\") + 1);
                std::string file_without_extension = base_filename.substr(0, base_filename.find_last_of('.'));
                std::string dump_path = config_->dump_dir + (config_->dump_dir.back() == '/' ? "" : "/") + "dump_" + file_without_extension + ".";
                dump_path += imageDumpFormatToString(config_->dump_format);
                pipeline_error = osd_dump(dump_path, frame_buffer_, config_->dump_format, config_->dump_quality);
            }
            pipeline_error = commit_planes(flg_primary, flg_osd, frame_buffer_);
        }

        if (input_mode == InputMode::CAMERA) {
            video_capture_release_frame(handle_, &buf.frame);
        } else if (!buf.input_path.empty()) {   // image mode
            buf.raw_frame.free();
            if (flg_primary && config_->fixed_fps == 0.0f) {
                sleep(3); // Sleep to allow OSD to render (skipped when fixed_fps is set)
                if (flg_ini == false) {
                    sleep(3);
                    flg_ini = true;
                }
            }
        }

        flg_primary = false;
        auto t5 = std::chrono::high_resolution_clock::now();
        buf.postprocess_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t5 - t4).count();
        
        // Log timing information
        if (!config_->debug_dir.empty()) {
            time_logger.addTiming(buf.input_path.empty() ? std::to_string(buf.idx.load()) : buf.input_path, buf.preprocess_ms, buf.network_ms, buf.postprocess_ms);
        }

        processed++;
        frame_idx++;
        time_logger.updateFPS();
    }
    
    std::cout << "[SINGLE THREAD] Processing completed. Total frames: " << processed << std::endl;
    deinit_osd();
    
    // Export timing information
    if (!config_->debug_dir.empty()) {
        time_logger.report();
        std::string timing_path = config_->debug_dir;
        if (timing_path.back() != '/')
            timing_path += '/';
        timing_path += "timings_single_thread.txt";
        time_logger.export_to(timing_path);
        std::cout << "Single-thread timing details exported to: " << timing_path << std::endl;
    }
    return pipeline_error;
}

bool InferencePipelineBase::init_camera_capture(int& c_width, int& c_height, di1media::VIDEO_FMT& dmp_format_out) {
    video_capture_config_t config = {
        .timeout_ms = 2000, // Default timeout
        .buffer_count = 2,  // Default buffer count
        .memory_type = VIDEO_CAPTURE_MEMORY_AUTO // Default memory type (auto: USERPTR -> MMAP)
    };
    config.buffer_count = num_buffers_; // Use the same number of buffers as in the pipeline

    // Auto-detect the best available camera
    std::string selected_camera = select_best_camera();
    std::cout << "[CAMERA INIT] Using camera: " << selected_camera << std::endl;

    // Determine camera type and formats
    bool is_icatch = is_icatch_camera(selected_camera);
    uint32_t v4l2_format = is_icatch ? V4L2_PIX_FMT_ICA1 : V4L2_PIX_FMT_YUYV;

    di1media::VIDEO_FMT dmp_format;
    if (format_to_video_format(v4l2_format, &dmp_format) != 0) {
        std::cerr << "[CAMERA INIT] Failed to convert pixel format" << std::endl;
        return false;
    }

    if (c_width == 0 || c_height == 0) {
        if (is_icatch) {
            // For iCatch cameras, use frame buffer size
            c_width = frame_buffer_->width();
            c_height = frame_buffer_->height();
            std::cout << "[CAMERA INIT] iCatch camera: using frame buffer resolution "
                      << c_width << "x" << c_height << std::endl;
        }
        else {
            // For USB cameras, query the actual maximum supported resolution
            int max_width = 0, max_height = 0;

            if (video_capture_query_max_resolution(selected_camera.c_str(), v4l2_format, &max_width, &max_height) == 0) {
                c_width = max_width;
                c_height = max_height;
                std::cout << "[CAMERA INIT] USB camera: using queried maximum resolution "
                          << c_width << "x" << c_height << std::endl;
            }
            else {
                // Fallback to frame buffer size if query failed
                c_width = frame_buffer_->width();
                c_height = frame_buffer_->height();
                std::cout << "[CAMERA INIT] USB camera: failed to query resolutions, using frame buffer resolution "
                          << c_width << "x" << c_height << std::endl;
            }
        }
    }
    std::cout << std::dec << "Camera resolution: " << c_width << "x" << c_height << std::endl;

    std::cout << "[CAMERA INIT] Camera type: " << (is_icatch ? "ICATCH" : "USB")
              << ", Format: " << (is_icatch ? "ICA1" : "YUYV") << std::endl;

    handle_ = video_capture_init_ex((char*)selected_camera.c_str(), v4l2_format, c_width, c_height, &config);
    if (handle_ == NULL) {
        std::cerr << "Failed to initialize video capture with " << selected_camera << ", trying fallback devices..." << std::endl;

        // Try fallback devices if the selected one fails
        std::vector<std::string> fallback_devices = {"/dev/video1", "/dev/video0", "/dev/video2"};
        for (const auto& fallback : fallback_devices) {
            if (fallback == selected_camera) continue; // Skip already tried device

            std::cout << "[CAMERA INIT] Trying fallback: " << fallback << std::endl;

            // Determine format for fallback device
            bool fallback_is_icatch = is_icatch_camera(fallback);
            uint32_t fallback_v4l2_format = fallback_is_icatch ? V4L2_PIX_FMT_ICA1 : V4L2_PIX_FMT_YUYV;
            di1media::VIDEO_FMT fallback_dmp_format;

            if (format_to_video_format(fallback_v4l2_format, &fallback_dmp_format) == 0) {
                handle_ = video_capture_init_ex((char*)fallback.c_str(), fallback_v4l2_format, c_width, c_height, &config);
                if (handle_ != NULL) {
                    std::cout << "[CAMERA INIT] Successfully initialized with fallback: " << fallback
                             << " (" << (fallback_is_icatch ? "ICATCH/ICA1" : "USB/YUYV") << ")" << std::endl;
                    selected_camera = fallback;
                    is_icatch = fallback_is_icatch;
                    v4l2_format = fallback_v4l2_format;
                    dmp_format = fallback_dmp_format;
                    break;
                }
            }
        }

        if (handle_ == NULL) {
            std::cerr << "Failed to initialize video capture with any available device" << std::endl;
            return false;
        }
    }

    dmp_format_out = dmp_format;
    return true;
}

int InferencePipelineBase::run_camera_mode(int c_width, int c_height, bool multi_thread) {
    // Create debug_dir if it doesn't exist
    struct stat st = {0};
    if (!config_->debug_dir.empty() && stat(config_->debug_dir.c_str(), &st) == -1) {
        mkdir(config_->debug_dir.c_str(), 0755);
    }

    di1media::VIDEO_FMT dmp_format;
    if (!init_camera_capture(c_width, c_height, dmp_format)) {
        return -1;
    }

    const InputMode input_mode = InputMode::CAMERA;
    int pipeline_ret = 0;
    if (multi_thread) {
        pipeline_ret = run_pipeline([&](di1media::Image& img, video_frame_t& frame, std::string& id) {
            bool ok = (video_capture_get_frame(handle_, &frame) == 0);
            img = di1media::Image(frame.width, frame.height, frame.paddr, (uint8_t*)frame.vaddr,
                                   dmp_format, static_cast<uint32_t>(frame.size));
            id.clear(); // No file path for camera
            return ok;
        }, input_mode);
    }
    else {
        pipeline_ret = run_pipeline_single_thread([&](di1media::Image& img, video_frame_t& frame, std::string& id) {
            bool ok = (video_capture_get_frame(handle_, &frame) == 0);
            img = di1media::Image(frame.width, frame.height, frame.paddr, (uint8_t*)frame.vaddr,
                                   dmp_format, static_cast<uint32_t>(frame.size));
            id.clear(); // No file path for camera
            return ok;
        }, input_mode);
    }

    video_capture_cleanup(handle_);
    handle_ = NULL;
    return pipeline_ret;
}

/* Single fast capture+sync-inference+display loop, decoupled from a slow
   run_inference_async() the app runs on its own thread. */
int InferencePipelineBase::run_camera_mode_live(int c_width, int c_height) {
    di1media::VIDEO_FMT dmp_format;
    if (!init_camera_capture(c_width, c_height, dmp_format)) {
        return -1;
    }

    auto get_next_frame = [&](di1media::Image& img, video_frame_t& frame, std::string& id) {
        bool ok = (video_capture_get_frame(handle_, &frame) == 0);
        img = di1media::Image(frame.width, frame.height, frame.paddr, (uint8_t*)frame.vaddr,
                               dmp_format, static_cast<uint32_t>(frame.size));
        id.clear(); // No file path for camera
        return ok;
    };

    static std::atomic<bool> g_sigint{false};
    struct sigaction sa{};
    sa.sa_handler = [](int){ g_sigint.store(true); };
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    TimeLogger time_logger(config_->fixed_fps);
    int processed = 0;
    int frame_idx = 0;
    int pipeline_error = 0;

    BufferSlot& buf = *buffers_[0];
    time_logger.start();

    if (osd_initialize(config_->osd_width, config_->osd_height) != 0) {
        std::cerr << "Failed to initialize OSD." << std::endl;
        video_capture_cleanup(handle_);
        handle_ = NULL;
        return -1;
    }

    /* The app's run_inference_async() knows nothing about this loop's buffers beyond what 
    run_inference_sync() publishes to it internally. */
    std::thread async_thread(&InferencePipelineBase::run_inference_async, this);
    struct WorkerJoinGuard {
        InferencePipelineBase* self;
        std::thread& t;
        ~WorkerJoinGuard() {
            self->request_inference_async_stop();
            if (t.joinable()) t.join();
        }
    } worker_join_guard{this, async_thread};

    const bool flg_osd = true;
    while (true) {
        if (g_sigint.load()) break;
        if (config_->num_frames > 0 && frame_idx >= config_->num_frames) break;

        buf.idx.store(frame_idx);

        std::string frame_id;
        if (!get_next_frame(buf.raw_frame, buf.frame, frame_id)) break;

        buf.input_path = frame_id;
        if (!prepare_ica1_frame(buf) || !preprocess(buf)) {
            std::cerr << "Failed to preprocess frame." << std::endl;
            video_capture_release_frame(handle_, &buf.frame);
            break;
        }

        /* Blit the live frame straight to the framebuffer, kept independent of
        run_inference_sync()'s speed so the video itself never stalls. */
        bool flg_primary = copy_buffer_to_frame_buffer(buf);

        if (flg_primary) {
            if (!run_inference_sync(buf)) {
                std::cerr << "Sync inference failed, frame " << frame_idx << " -- keeping last known overlay" << std::endl;
            }
            postprocess(buf, time_logger.getFPS());
            pipeline_error = commit_planes(flg_primary, flg_osd, frame_buffer_);
        }

        video_capture_release_frame(handle_, &buf.frame);

        processed++;
        frame_idx++;
        time_logger.updateFPS();
    }

    std::cout << "[LIVE OVERLAY] Processing completed. Total frames: " << processed << std::endl;
    deinit_osd();
    video_capture_cleanup(handle_);
    handle_ = NULL;
    return pipeline_error;
}

int InferencePipelineBase::run_image_mode(int num_images) {
    // Create debug_dir if it doesn't exist
    struct stat st = {0};
    if (!config_->debug_dir.empty() && stat(config_->debug_dir.c_str(), &st) == -1) {
        mkdir(config_->debug_dir.c_str(), 0755);
    }
    if (!config_->dump_dir.empty() && stat(config_->dump_dir.c_str(), &st) == -1) {
        mkdir(config_->dump_dir.c_str(), 0755);
    }

    if (config_->image_folder[0] != '/') {
        char cwd[1024];
        if (getcwd(cwd, sizeof(cwd)) == nullptr) {
            std::cerr << "[ERROR] Failed to get current working directory." << std::endl;
            return -1;
        }
        config_->image_folder = std::string(cwd) + "/" + config_->image_folder;
    }
    if (config_->image_folder[config_->image_folder.size() - 1] != '/') {
        config_->image_folder += "/";
    }

    std::vector<std::string> image_files = get_image_files(config_->image_folder);
    if (image_files.empty()) {
        std::cerr << "[ERROR] No images found in folder: " << config_->image_folder << "\n"
                  << "  Please check that the directory exists and contains images." << std::endl;
        return -1;
    }

    size_t image_idx = 0;
    size_t max_images = std::min(static_cast<size_t>(num_images), image_files.size());
    const InputMode input_mode = InputMode::IMAGE;

    return run_pipeline_single_thread([&](di1media::Image& img, video_frame_t& frame, std::string& id) {
        if (image_idx >= max_images) return false;
        id = image_files[image_idx];
        uint32_t i_width, i_height;
        di1media::Image yuv_image;
        // read and decompress JPEG image to YUV format
        if (!di1media::read_jpeg_to_yuv(id.c_str(), i_width, i_height, yuv_image)) {
            std::cerr << "Failed to read and decompress JPEG image\n"
                      << "  (File: " << id << ")" << std::endl;
            return false;
        }
        if (0 != img.alloc(i_width, i_height, di1media::VIDEO_FMT_ICA1)) {
            std::cerr << "Failed to allocate ICA1 memory\n"
                      << "  (File: " << id << ")" << std::endl;
            yuv_image.free();
            return false;
        }
        if (di1media::image_convert(&img, &yuv_image) < 0) {
            std::cerr << "Failed to convert YUV to ICA1 format\n"
                      << "  (File: " << id << ")" << std::endl;
            yuv_image.free();
            img.free();
            return false;
        }
        yuv_image.free();
        image_idx++;
        std::cout << "[IMAGE MODE] Processing image: " << id << std::endl;
        return true;
    }, input_mode);
}

int InferencePipelineBase::warm_up(const std::vector<std::string>& image_files) {
    std::cout << "[WARM-UP] Running dummy image through pipeline..." << std::endl;
    uint32_t i_width, i_height;
    di1media::Image yuv_image;
    BufferSlot& warmup_buf = *buffers_[0];
    // read and decompress JPEG image to YUV format
    if (!di1media::read_jpeg_to_yuv(image_files[0].c_str(), i_width, i_height, yuv_image)) {
        std::cerr << "Failed to read and decompress JPEG image\n"
                    << "  (File: " << image_files[0] << ")" << std::endl;
        return -1;
    }

    if (0 != warmup_buf.raw_frame.alloc(i_width, i_height, di1media::VIDEO_FMT_ICA1)) {
        std::cerr << "Failed to allocate dummy memory for warm up\n"
                    << "  (File: " << image_files[0] << ")" << std::endl;
        yuv_image.free();
        return -1;
    }

    if (di1media::image_convert(&warmup_buf.raw_frame, &yuv_image) < 0) {
        std::cerr << "Failed to convert YUV to ICA1 format\n"
                    << "  (File: " << image_files[0] << ")" << std::endl;
        yuv_image.free();
        warmup_buf.raw_frame.free();
        return -1;
    }
    yuv_image.free();

    preprocess(warmup_buf);
    run_inference(warmup_buf);
    warmup_buf.raw_frame.free();
    return 0;
}