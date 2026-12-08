/* Copyright (c) 2025 Digital Media Professionals Inc. All rights reserved. */
// time_logger.hpp
#pragma once
#include <deque>
#include <string>
#include <mutex>

/**
 * @brief Maximum number of log entries to keep
 */
#define MAX_LOG_ENTRIES 10000

/**
 * @brief A utility class for measuring and logging execution times and FPS (Frames Per Second)
 * 
 * The TimeLogger class provides functionality to:
 * - Track and calculate current FPS
 * - Optionally enforce FPS limiting to a fixed rate
 * - Log timing data for preprocessing, network inference, and postprocessing stages
 * - Export collected timing data to files for analysis
 * - Thread-safe operations through internal mutex protection
 * 
 * 
 * @note All timing operations are thread-safe and can be called from multiple threads
 * @note When fixed_fps is set > 0, the class will enforce frame rate limiting
 */
class TimeLogger {
public:
    /**
     * @brief Construct a new Time Logger object
     * @param fixed_fps 
     */
    TimeLogger(float fixed_fps);

    /**
     * @brief Start the timer for FPS calculation
     */
    void start();

    /**
     * @brief Compute and update the current FPS
     * If fixed_fps_ > 0, also enforce FPS limiting
     */
    void updateFPS();

    /**
     * @brief Get the current FPS value
     * @return float Current FPS value
     */
    float getFPS() const;

    /**
     * @brief Adds a timing entry for a specific label
     * 
     * @param label The label for the timing entry
     * @param pre The time taken for preprocessing
     * @param net The time taken for network inference
     * @param post The time taken for postprocessing
     */
    void addTiming(const std::string& label, long long pre, long long net, long long post);

    /**
     * @brief Reports the timing statistics in the console
     */
    void report() const;

    /**
     * @brief Exports the timing statistics to a file
     * 
     * @param filename The name of the file to export to
     */
    void export_to(const std::string& filename) const;

private:
    /**
     * @brief Adds an element to the back of the deque.
     * 
     * If the deque has reached its maximum size, the front element is removed
     * before adding the new element to maintain the size constraint.
     * 
     * @param data The deque to which the element will be added
     * @param value The element to add to the back of the deque
     */
    template<typename T>
    void push_back_deque(std::deque<T>& data, const T& value);

    /* FPS tracking */
    float current_fps_ = 0.0f;
    int frame_count_ = 0;
    std::chrono::time_point<std::chrono::steady_clock> lastTimeFPS_;
    std::chrono::time_point<std::chrono::steady_clock> lastCallTimeUpdate_;

    /* FPS limiting */
    float fixed_fps_;
    int64_t frame_fixed_duration_us_;

    /* Timing data */
    std::deque<std::string> labels_;
    std::deque<long long> preprocess_, network_, postprocess_;

    /* Mutex for thread safety */
    mutable std::mutex mtx_;
};