/* Copyright (c) 2025 Digital Media Professionals Inc. All rights reserved. */
// time_logger.cpp
#include "time_logger.hpp"
#include <fstream>
#include <unistd.h>
#include <algorithm>
#include <numeric>
#include <iostream>

TimeLogger::TimeLogger(float fixed_fps = 0.0f) : fixed_fps_(fixed_fps) {
    /* Init frame fixed duration for fps limiting if fixed_fps_ is greater than 0 */
    frame_fixed_duration_us_ = (fixed_fps_ > 0) ? static_cast<int64_t>(1000000.0 / fixed_fps_) : 0;
}

void TimeLogger::start() {
    std::lock_guard<std::mutex> lock(mtx_);
    lastTimeFPS_ = lastCallTimeUpdate_ = std::chrono::steady_clock::now();
    frame_count_ = 0;
}

void TimeLogger::updateFPS() {
    std::lock_guard<std::mutex> lock(mtx_);
    frame_count_++;
    auto now = std::chrono::steady_clock::now();
    /* Time elapsed since last FPS calculation */
    auto elapsed_time_FPS_us = std::chrono::duration_cast<std::chrono::microseconds>(now - lastTimeFPS_).count();

    /* FPS limiting */
    if (fixed_fps_ > 0.0f) {
        /* Time elapsed since last FPS limiting call */
        auto elapsed_time_call_us = std::chrono::duration_cast<std::chrono::microseconds>(now - lastCallTimeUpdate_).count();
        if (elapsed_time_call_us < frame_fixed_duration_us_) {
            usleep((frame_fixed_duration_us_ - elapsed_time_call_us)); // Sleep to limit FPS
            /* Update elapsed time since last FPS calculation */
            now = std::chrono::steady_clock::now();
            elapsed_time_FPS_us = std::chrono::duration_cast<std::chrono::microseconds>(now - lastTimeFPS_).count();
        }
    }

    lastCallTimeUpdate_ = now;

    /* FPS calculation */
    if (elapsed_time_FPS_us >= 1000000){
        current_fps_ = (float)frame_count_ * 1000000.0f / elapsed_time_FPS_us;
        frame_count_ = 0;
        lastTimeFPS_ = now;
    }
}

float TimeLogger::getFPS() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return current_fps_;
}

void TimeLogger::addTiming(const std::string& label, long long pre, long long net, long long post) {
    std::lock_guard<std::mutex> lock(mtx_);
    push_back_deque(labels_, label);
    push_back_deque(preprocess_, pre);
    push_back_deque(network_, net);
    push_back_deque(postprocess_, post);
}

void TimeLogger::report() const {
    if (preprocess_.size() == 0) return;
    auto stats = [](const std::deque<long long>& v) {
        long long min = *std::min_element(v.begin(), v.end());
        long long max = *std::max_element(v.begin(), v.end());
        double avg = std::accumulate(v.begin(), v.end(), 0.0) / v.size();
        return std::make_tuple(min, max, avg);
    };
    long long pre_min, pre_max, net_min, net_max, post_min, post_max;
    double pre_avg, net_avg, post_avg;
    std::tie(pre_min, pre_max, pre_avg) = stats(preprocess_);
    std::tie(net_min, net_max, net_avg) = stats(network_);
    std::tie(post_min, post_max, post_avg) = stats(postprocess_);
    std::cout << "\n=== Timing Summary (ms) ===" << std::endl;
    std::cout << "Preprocess: min=" << std::dec << pre_min << ", max=" << std::dec << pre_max << ", avg=" << pre_avg << std::endl;
    std::cout << "Inference : min=" << std::dec << net_min << ", max=" << std::dec << net_max << ", avg=" << net_avg << std::endl;
    std::cout << "Postproc  : min=" << std::dec << post_min << ", max=" << std::dec << post_max << ", avg=" << post_avg << std::endl;
}

void TimeLogger::export_to(const std::string& filename) const {
    std::lock_guard<std::mutex> lock(mtx_);
    std::ofstream ofs(filename);
    if (!ofs.is_open()) {
        std::cerr << "Failed to open file for exporting timings: " << filename << std::endl;
        return;
    }
    ofs << "image,preprocess_ms,inference_ms,postprocess_ms\n";
    for (size_t i = 0; i < labels_.size(); ++i) {
        ofs << labels_[i] << "," << preprocess_[i] << "," << network_[i] << "," << postprocess_[i] << "\n";
    }
    ofs.close();
}

template<typename T>
void TimeLogger::push_back_deque(std::deque<T>& data, const T& value) {
    if (data.size() >= MAX_LOG_ENTRIES) {
        data.pop_front();
    }
    data.push_back(value);
}
