/* Copyright (c) 2026 Digital Media Professionals Inc. All rights reserved. */
#pragma once

#include "vgaux.h"
#include "oswrap_utils.h"
#include <vector>
#include <memory>
#include <iostream>

/**
 * @namespace drawing_utils
 * @brief Provides utilities for drawing paths and landmarks using OpenVG.
 *
 * This namespace contains classes and structures for configuring and managing
 * vector graphics drawing operations, particularly for landmark visualization
 * and path rendering.
 */
namespace drawing_utils {

    /**
     * @enum DrawBufferLoadingType
     * @brief Specifies the method for loading drawing buffers.
     *
     * @var DrawBufferLoadingType::VG_STANDARD
     * Standard OpenVG loading method. Refer to VG_PATH_FORMAT_STANDARD.
     *
     * @var DrawBufferLoadingType::VG_DIRECT_LOAD
     * Direct loading method for OpenVG. Refer to VG_PATH_DIRECT_LOAD_DMP.
     *
     * @var DrawBufferLoadingType::VG_DMP_NATIVE_DIRECT_LOAD
     * DMP native direct loading method for optimized performance. Refer to VG_PATH_FORMAT_DMP_NATIVE_DIRECT_LOAD_DMP.
     */
    enum class DrawBufferLoadingType {
        VG_STANDARD,
        VG_DIRECT_LOAD,
        VG_DMP_NATIVE_DIRECT_LOAD
    };

    /**
     * @struct PathDrawingStyles
     * @brief Defines styling properties for path rendering.
     *
     * @var PathDrawingStyles::line_width
     * Width of the line stroke.
     *
     * @var PathDrawingStyles::line_color
     * Color of the line using VGAUX_COLOR type.
     *
     * @var PathDrawingStyles::line_alpha
     * Alpha transparency value for the line (0.0 to 1.0).
     *
     * @var PathDrawingStyles::fill_path
     * Whether to fill the interior of the path.
     */
    struct PathDrawingStyles {
        float line_width;
        VGAUX_COLOR line_color;
        float line_alpha;
        bool fill_path;
    };

    /**
     * @enum IndexAxisMode
     * @brief Specifies which coordinate axes to use from indexed data.
     *
     * @var IndexAxisMode::ID_X_Y
     * Use both X and Y coordinates from the indexed data.
     *
     * @var IndexAxisMode::ID_X
     * Use only X coordinate from the indexed data.
     *
     * @var IndexAxisMode::ID_Y
     * Use only Y coordinate from the indexed data.
     */
    enum class IndexAxisMode {
        ID_X_Y,
        ID_X,
        ID_Y
    };

    /**
     * @struct IndexCoordinate
     * @brief Represents a coordinate reference with optional offsets.
     *
     * @var IndexCoordinate::index
     * Index into the coordinate data array.
     *
     * @var IndexCoordinate::axis_mode
     * Specifies which axes to use from the indexed coordinate.
     *
     * @var IndexCoordinate::x_offset
     * Offset to apply to the X coordinate.
     *
     * @var IndexCoordinate::y_offset
     * Offset to apply to the Y coordinate.
     */
    struct IndexCoordinate{
        int index;
        IndexAxisMode axis_mode;
        float x_offset;
        float y_offset;
        // Constructor
        IndexCoordinate(int index, IndexAxisMode mode = IndexAxisMode::ID_X_Y, float x_offset = 0, float y_offset = 0)
            : index(index), axis_mode(mode), x_offset(x_offset), y_offset(y_offset) {}
    };

    /**
     * @struct PathCommandPointIndex
     * @brief Associates OpenVG path commands with coordinate indices.
     *
     * @var PathCommandPointIndex::path_commands
     * Sequence of OpenVG path commands (e.g., MOVE_TO, LINE_TO).
     *
     * @var PathCommandPointIndex::point_indexes
     * Corresponding coordinate indices for each path command.
     */
    struct PathCommandPointIndex {
        std::vector<VGubyte> path_commands;
        std::vector<IndexCoordinate> point_indexes;
    };

    /**
     * @class DrawModeBase
     * @brief Abstract base class for different drawing modes.
     *
     * Provides common functionality for path generation and styling configuration.
     * Derived classes must implement the generatePathCommands() method to define
     * specific drawing behaviors.
     */
    class DrawModeBase {
    public:
        /**
         * @brief Default constructor.
         */
        DrawModeBase();

        /**
         * @brief Constructs with specified drawing styles and loading type.
         * @param styles The path drawing styles to apply.
         * @param loading_type The buffer loading method to use.
         */
        DrawModeBase(const PathDrawingStyles& styles, DrawBufferLoadingType loading_type);
        virtual ~DrawModeBase();

        DrawModeBase(const DrawModeBase&) = delete;
        DrawModeBase& operator=(const DrawModeBase&) = delete;
        DrawModeBase(DrawModeBase&&) = delete;
        DrawModeBase& operator=(DrawModeBase&&) = delete;

        /**
         * @brief Prints the generated path commands for debugging.
         */
        void printGeneratedPathCommands();

        // Getters and setters
        /**
         * @brief Sets the path drawing styles.
         * @param styles The new drawing styles to apply.
         */
        void setPathDrawingStyles(const PathDrawingStyles& styles);
        /**
         * @brief Gets the current path drawing styles.
         * @return The current PathDrawingStyles configuration.
         */
        PathDrawingStyles getPathDrawingStyles() const;
        /**
         * @brief Sets the draw buffer loading type.
         * @param loading_type The new loading type to use.
         */
        void setDrawBufferLoadingType(DrawBufferLoadingType loading_type);
        /**
         * @brief Gets the current draw buffer loading type.
         * @return The current DrawBufferLoadingType.
         */
        DrawBufferLoadingType getDrawBufferLoadingType() const;
        /**
         * @brief Gets the generated path commands and point indices.
         * @return Reference to the PathCommandPointIndex structure.
         */
        const PathCommandPointIndex& getPathCommandPointIndex() const;

        /**
         * @brief Returns true when this draw mode uses OSWrapper path buffers.
         */
        bool usesPathBuffers() const;

        /**
         * @brief Ensure per-instance path buffers are allocated/resized for drawing.
         * @param path_data_size Required path data buffer size in bytes.
         * @param rewrite_commands Whether to refresh path command buffer contents.
         * @return 0 on success, -1 on failure.
         */
        int preparePathBuffers(size_t path_data_size, bool rewrite_commands);

        /**
         * @brief Write one chunk of path data into this instance's path data buffer.
         * @param offset Destination byte offset.
         * @param data Source pointer.
         * @param data_size Number of bytes.
         * @return 0 on success, -1 on failure.
         */
        int writePathData(size_t offset, const void *data, size_t data_size) const;

        /**
         * @brief Access per-instance path command buffer metadata.
         */
        const BUFFER_INFO* getPathSegmentsBuffer() const;

        /**
         * @brief Access per-instance path data buffer metadata.
         */
        const BUFFER_INFO* getPathDataBuffer() const;

    protected:
        PathDrawingStyles _path_drawing_styles;
        DrawBufferLoadingType _draw_buffer_loading_type;
        PathCommandPointIndex _path_command_point_idx;
        BUFFER_INFO _path_segments_buffer = {};
        BUFFER_INFO _path_data_buffer = {};
        bool _path_buffers_initialized = false;

        int initializePathBuffers();
        void releasePathBuffers();
        int updateBufferSize(BUFFER_INFO *bufferInfo, size_t newSize, OSWUT_BUFFER_TYPE buf_type) const;

        /**
         * @brief Pure virtual method to generate path commands.
         * Must be implemented by derived classes to define specific drawing logic.
         */
        virtual void generatePathCommands() = 0;
    };


    /**
     * @class DrawLandmarkConnections
     * @brief Draws connections between landmark points.
     *
     * Creates line segments connecting pairs of landmark points based on the
     * provided connection specifications. Supports command optimization for
     * improved performance.
     */
    class DrawLandmarkConnections : public DrawModeBase {
    public:
        /**
         * @brief Constructs with connection specifications.
         * @param connections Vector of index pairs defining point connections.
         * @param optimize_commands Whether to optimize the path commands (default: true).
         */
        DrawLandmarkConnections(const std::vector<std::pair<int, int>>& connections, bool optimize_commands = true);
        /**
         * @brief Constructs with full configuration.
         * @param connections Vector of index pairs defining point connections.
         * @param styles The path drawing styles to apply.
         * @param loading_type The buffer loading method to use.
         * @param optimize_commands Whether to optimize the path commands (default: true).
         */
        DrawLandmarkConnections(const std::vector<std::pair<int, int>>& connections, const PathDrawingStyles& styles, DrawBufferLoadingType loading_type, bool optimize_commands = true);
        /**
         * @brief Constructs with primitive style params (helper for call sites).
         */
        DrawLandmarkConnections(const std::vector<std::pair<int, int>>& connections,
                    float line_width,
                    VGAUX_COLOR line_color,
                    float line_alpha,
                    bool fill_path,
                    DrawBufferLoadingType loading_type,
                    bool optimize_commands = true);
        /**
         * @brief Destructor.
         */
        ~DrawLandmarkConnections();

    private:
        const std::vector<std::pair<int, int>> & _connections;
        bool _optimize_commands;

        /**
         * @brief Generates path commands for drawing landmark connections.
         * Overrides the pure virtual method from DrawModeBase.
         */
        void generatePathCommands() override;
    };

    /**
     * @class DrawLandmarkPoints
     * @brief Draws individual landmark points.
     *
     * Creates visual markers for a specified number of landmark points.
     */
    class DrawLandmarkPoints : public DrawModeBase {
    public:
        /**
         * @brief Constructs with the number of points to draw.
         * @param nb_points Number of landmark points to render.
         */
        DrawLandmarkPoints(unsigned int nb_points);
        /**
         * @brief Constructs with full configuration.
         * @param nb_points Number of landmark points to render.
         * @param styles The path drawing styles to apply.
         * @param loading_type The buffer loading method to use.
         */
        DrawLandmarkPoints(unsigned int nb_points, const PathDrawingStyles& styles, DrawBufferLoadingType loading_type);
        /**
         * @brief Constructs with primitive style params (helper for call sites).
         */
        DrawLandmarkPoints(unsigned int nb_points,
                   float line_width,
                   VGAUX_COLOR line_color,
                   float line_alpha,
                   bool fill_path,
                   DrawBufferLoadingType loading_type);
        /**
         * @brief Destructor.
         */
        ~DrawLandmarkPoints();
    private:
        const unsigned int _nb_points;

        /**
         * @brief Generates path commands for drawing landmark points.
         * Overrides the pure virtual method from DrawModeBase.
         */
        void generatePathCommands() override;
    };

} // namespace drawing_utils