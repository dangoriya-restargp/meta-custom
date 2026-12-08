/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#pragma once
#include <vector>
#include <string>
#include <atomic>
#include <thread>
#include <condition_variable>
#include "dmp_a3000.h"
#include "model_config.hpp"
#include "cv_image.h"
#include "drm_plane.h"
#include "capture.h"
#include "utils.hpp"
#include "model_types.hpp"
#include <functional>
#include <unordered_map>

enum BufferState {
    IDLE = 0,
    PREPROCESSING = 1,
    READY_FOR_INFERENCE = 2,
    INFERENCING = 3,
    READY_FOR_POSTPROCESS = 4,
    POSTPROCESSING = 5
};

struct BufferSlot {
    BufferSlot() : idx(0), state(IDLE) {};

    // Buffer index and state are atomic coordination variables
    std::atomic<int> idx; // Buffer index
    std::atomic<BufferState> state;

    di1media::Image raw_frame;

    /* ICA1 view of raw_frame, populated once per frame by InferencePipelineBase. 
    Apps and the display/framebuffer path should always use this instead of branching on raw_frame.fmt themselves */
    di1media::Image ica1_frame;
    /* Persistent YUV422 scratch buffer for the YUYV422->ICA1 conversion above (hardware can only convert YUYV422->ICA1 via an intermediate YUV422 step). 
    Not for direct use elsewhere. */
    di1media::Image ica1_conv_scratch;

    video_frame_t frame;

    std::string label;
    long long preprocess_ms = 0, network_ms = 0, postprocess_ms = 0, draw_ms = 0, cap_ms = 0;
    std::string input_path; // Added to store input image filename
    bool inference_ok = true; // Set to false if inference failed for this frame
};

class InferencePipelineBase {
public:
    InferencePipelineBase(int num_buffers, InputMode input_mode = InputMode::CAMERA);
    virtual ~InferencePipelineBase();

    int run_camera_mode(int c_width = 0, int c_height = 0, bool multi_thread = true);
    int run_image_mode(int num_images);
    int run_pipeline(std::function<bool(di1media::Image&, video_frame_t& frame, std::string&)> get_next_frame, InputMode input_mode);
    int run_pipeline_single_thread(std::function<bool(di1media::Image&, video_frame_t& frame, std::string&)> get_next_frame, InputMode input_mode);

    /**
     * @brief Run the camera mode live loop.
     * 
     * This function captures frames from the camera, runs synchronous inference on each frame, and displays the results.
     * It also runs an asynchronous inference stage on a separate thread, which can be used for more complex or time-consuming processing.
     * 
     * @param c_width The camera capture width.
     * @param c_height The camera capture height.
     * @return int 0 on success, -1 on failure.
     */
    int run_camera_mode_live(int c_width = 0, int c_height = 0);

protected:
    virtual bool preprocess(BufferSlot& buf) = 0;
    virtual bool run_inference(BufferSlot& buf) = 0;
    virtual bool postprocess(BufferSlot& buf, float fps) = 0;

    /**
     * @brief Run the synchronous inference stage on the given buffer slot.
     * 
     * Used in the run_camera_mode_live() loop to perform inference on the current frame.
     * 
     * @param buf The buffer slot containing the input data.
     * @return true if the inference was successful.
     * @return false if the inference failed.
     */
    virtual bool run_inference_sync(BufferSlot& buf) { return true; }

    /**
     * @brief Run the asynchronous inference stage on the given buffer slot.
     * 
     * Used in the run_camera_mode_live() loop to perform inference on the current frame asynchronously.
     * It doesn't know anything about the buffers beyond what run_inference_sync() publishes to it internally.
     */
    virtual void run_inference_async() {}

    /**
     * @brief Request the asynchronous inference stage to stop.
     * 
     * This will signal the async worker to terminate gracefully.
     */
    virtual void request_inference_async_stop() {}

    std::unique_ptr<AppConfig> config_;
    int input_bytes_;
    int channels_, height_, width_;
    int fb_width_, fb_height_, fb_line_length_;
    int num_buffers_;
    std::vector<std::unique_ptr<BufferSlot>> buffers_;
    video_capture_handle_t handle_ = nullptr; // For camera mode
    DrmPlaneSurface* frame_buffer_ = nullptr; // For camera mode

private:
    int warm_up(const std::vector<std::string>& image_files);

    /**
     * @brief Populate buf.ica1_frame from buf.raw_frame, converting once if needed.
     *
     * Called once per frame, before preprocess()/postprocess() run, so every consumer (app model
     * preprocessing, and the shared display/framebuffer path) shares a single conversion instead
     * of each doing their own.
     *
     * @return false if raw_frame's format is unsupported or the conversion failed.
     */
    bool prepare_ica1_frame(BufferSlot& buf);


    /**
     * @brief Copy buf.ica1_frame to the primary frame buffer, used by every input mode.
     *
     * Copies directly when the source matches the frame buffer's geometry; otherwise
     * falls back to a keep-aspect resize so mismatched dimensions never misalign
     * scanlines or get stretched.
     *
     * @param ica1_buf Buffer whose ica1_frame (always ICA1, see prepare_ica1_frame()) is displayed.
     * @return true on success, false on failure (logged to stderr).
     */
    bool copy_buffer_to_frame_buffer(BufferSlot& ica1_buf);

    /**
     * @brief Initialize the camera capture.
     * 
     * If c_width or c_height is 0, it will be adjusted to the camera's default resolution.
     * 
     * @param c_width Width of the camera capture. Adjusted if initially 0.
     * @param c_height Height of the camera capture. Adjusted if initially 0.
     * @param dmp_format_out Output format of the camera capture.
     * @return true if the camera was successfully initialized.
     * @return false if no camera could be opened.
     */
    bool init_camera_capture(int& c_width, int& c_height, di1media::VIDEO_FMT& dmp_format_out);
};

/* Wrapper class for managing buffer slots with a specific type.
 * Allocates typed slots (TBufferSlot) while keeping the base interface BufferSlot*.
 * Use get_spe_buf() to recover the typed reference inside derived class methods. */
template<typename TBufferSlot = BufferSlot, typename TAppConfig = AppConfig>
class InferencePipeline : public InferencePipelineBase {
public:
    InferencePipeline(const TAppConfig& config) : InferencePipelineBase(config.num_buffers, config.input_mode) {
        config_ = std::make_unique<TAppConfig>(config); // Store a copy of the config in the derived class
        buffers_.reserve(num_buffers_);                 // Reserve space for buffer pointers
        for (int i = 0; i < num_buffers_; ++i) {
            buffers_.push_back(std::make_unique<TBufferSlot>());
        }
    }
    virtual ~InferencePipeline() override {
        buffers_.clear();
    }
protected:
    /**
     * @brief Get the specific buffer slot object
     * 
     * @param buf Base buffer slot reference     
     * @return TBufferSlot& Typed buffer slot reference
     */
    TBufferSlot& get_spe_buf(BufferSlot& buf) {
        return static_cast<TBufferSlot&>(buf);
    }
    const TBufferSlot& get_spe_buf(const BufferSlot& buf) const {
        return static_cast<const TBufferSlot&>(buf);
    }

    /**
     * @brief Get the app specific config object
     * 
     * @return TAppConfig& 
     */
    TAppConfig& get_spe_config() {
        return static_cast<TAppConfig&>(*config_);
    }

    const TAppConfig& get_spe_config() const {
        return static_cast<const TAppConfig&>(*config_);
    }
};