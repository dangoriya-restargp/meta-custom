/* Copyright (c) 2026 Digital Media Professionals Inc. All rights reserved. */
#include "drawing_utils.hpp"
#include "oswrap_utils.h"
#include <set>
#include <limits>

namespace drawing_utils {

    DrawModeBase::DrawModeBase() {
        // Default parameters
        _path_drawing_styles.line_width = 1.0f;
        _path_drawing_styles.line_color = VGAUX_WHITE;
        _path_drawing_styles.line_alpha = 1.0f;
        _path_drawing_styles.fill_path = false;

        _draw_buffer_loading_type = DrawBufferLoadingType::VG_STANDARD;
    }

    DrawModeBase::DrawModeBase(const PathDrawingStyles &styles, DrawBufferLoadingType loading_type) {
        _path_drawing_styles = styles;
        _draw_buffer_loading_type = loading_type;
    }

    DrawModeBase::~DrawModeBase() {
        releasePathBuffers();
    }

    void DrawModeBase::printGeneratedPathCommands() {
        std::cout << "Path Commands: ";
        for (size_t i = 0; i < _path_command_point_idx.path_commands.size(); i++) {
            std::cout << static_cast<int>(_path_command_point_idx.path_commands[i]) << " ";
        }
        std::cout << std::endl;

        std::cout << "Point Indexes: ";
        for (size_t i = 0; i < _path_command_point_idx.point_indexes.size(); i++) {
            std::cout << _path_command_point_idx.point_indexes[i].index << "(" << static_cast<int>(_path_command_point_idx.point_indexes[i].axis_mode) << "," << _path_command_point_idx.point_indexes[i].x_offset << "," << _path_command_point_idx.point_indexes[i].y_offset << ") ";
        }
        std::cout << std::endl;
    }

    void DrawModeBase::setPathDrawingStyles(const PathDrawingStyles &styles) {
        _path_drawing_styles = styles;
    }

    PathDrawingStyles DrawModeBase::getPathDrawingStyles() const {
        return _path_drawing_styles;
    }

    void DrawModeBase::setDrawBufferLoadingType(DrawBufferLoadingType loading_type) {
        _draw_buffer_loading_type = loading_type;
    }

    DrawBufferLoadingType DrawModeBase::getDrawBufferLoadingType() const {
        return _draw_buffer_loading_type;
    }

    const PathCommandPointIndex& DrawModeBase::getPathCommandPointIndex() const {
        return _path_command_point_idx;
    }

    bool DrawModeBase::usesPathBuffers() const {
        return _draw_buffer_loading_type == DrawBufferLoadingType::VG_DIRECT_LOAD ||
               _draw_buffer_loading_type == DrawBufferLoadingType::VG_DMP_NATIVE_DIRECT_LOAD;
    }

    int DrawModeBase::updateBufferSize(BUFFER_INFO *bufferInfo, size_t newSize, OSWUT_BUFFER_TYPE buf_type) const {
        if (bufferInfo->length < newSize) {
            if (deallocateMapBuffer(bufferInfo) != 0) {
                std::cerr << "Error: deallocateMapBuffer failed while resizing path buffer." << std::endl;
                return -1;
            }
            if (allocateMapBuffer(newSize, buf_type, bufferInfo) != 0) {
                std::cerr << "Error: allocateMapBuffer failed while resizing path buffer." << std::endl;
                return -1;
            }
        }
        return 0;
    }

    int DrawModeBase::initializePathBuffers() {
        if (!usesPathBuffers() || _path_buffers_initialized) {
            return 0;
        }

        // Ensure OsWrap is initialized before allocating VG buffers
        if (!getOswrapInitializedState()) {
            if (osWrapperInitialize() != 0) {
                std::cerr << "Error: osWrapperInitialize failed in initializePathBuffers." << std::endl;
                return -1;
            }
        }

        const size_t cmd_size = _path_command_point_idx.path_commands.size();
        const size_t min_data_size = _path_command_point_idx.point_indexes.size() * 2 * sizeof(VGfloat);

        if (allocateMapBuffer(cmd_size, OSWUT_OPENVG_PATH_CMD_BUFFER, &_path_segments_buffer) != 0) {
            std::cerr << "Error: Failed to allocate per-draw-mode path command buffer." << std::endl;
            return -1;
        }
        if (allocateMapBuffer(min_data_size, OSWUT_OPENVG_PATH_DATA_BUFFER, &_path_data_buffer) != 0) {
            std::cerr << "Error: Failed to allocate per-draw-mode path data buffer." << std::endl;
            deallocateMapBuffer(&_path_segments_buffer);
            _path_segments_buffer = {};
            return -1;
        }

        if (cmd_size > 0 && writeToBuffer(_path_segments_buffer.id, 0, (int)cmd_size, _path_command_point_idx.path_commands.data()) != 0) {
            std::cerr << "Error: Failed to initialize per-draw-mode path command buffer." << std::endl;
            releasePathBuffers();
            return -1;
        }

        _path_buffers_initialized = true;
        return 0;
    }

    void DrawModeBase::releasePathBuffers() {
        if (_path_segments_buffer.id != nullptr) {
            deallocateMapBuffer(&_path_segments_buffer);
        }
        if (_path_data_buffer.id != nullptr) {
            deallocateMapBuffer(&_path_data_buffer);
        }
        _path_segments_buffer = {};
        _path_data_buffer = {};
        _path_buffers_initialized = false;
    }

    int DrawModeBase::preparePathBuffers(size_t path_data_size, bool rewrite_commands) {
        if (!usesPathBuffers()) {
            return 0;
        }
        if (initializePathBuffers() != 0) {
            return -1;
        }

        const size_t cmd_size = _path_command_point_idx.path_commands.size();
        if (updateBufferSize(&_path_segments_buffer, cmd_size, OSWUT_OPENVG_PATH_CMD_BUFFER) != 0) {
            return -1;
        }
        if (rewrite_commands && cmd_size > 0 &&
            writeToBuffer(_path_segments_buffer.id, 0, (int)cmd_size, _path_command_point_idx.path_commands.data()) != 0) {
            std::cerr << "Error: Failed to update per-draw-mode path command buffer." << std::endl;
            return -1;
        }

        if (updateBufferSize(&_path_data_buffer, path_data_size, OSWUT_OPENVG_PATH_DATA_BUFFER) != 0) {
            return -1;
        }

        return 0;
    }

    int DrawModeBase::writePathData(size_t offset, const void *data, size_t data_size) const {
        if (!usesPathBuffers() || !_path_buffers_initialized || _path_data_buffer.id == nullptr) {
            std::cerr << "Error: Path data buffer is not initialized for this draw mode." << std::endl;
            return -1;
        }
        if (offset > std::numeric_limits<unsigned int>::max()) {
            std::cerr << "Error: Path data offset exceeds writeToBuffer limit." << std::endl;
            return -1;
        }
        if (data_size > (size_t)std::numeric_limits<int>::max()) {
            std::cerr << "Error: Path data size exceeds writeToBuffer limit." << std::endl;
            return -1;
        }
        return writeToBuffer(_path_data_buffer.id, (unsigned int)offset, (int)data_size, data);
    }

    const BUFFER_INFO* DrawModeBase::getPathSegmentsBuffer() const {
        return _path_buffers_initialized ? &_path_segments_buffer : nullptr;
    }

    const BUFFER_INFO* DrawModeBase::getPathDataBuffer() const {
        return _path_buffers_initialized ? &_path_data_buffer : nullptr;
    }

    /* DrawLandmarkConnections */
    DrawLandmarkConnections::DrawLandmarkConnections(const std::vector<std::pair<int, int>>& connections, bool optimize_commands)
        : DrawModeBase(), _connections(connections), _optimize_commands(optimize_commands) {

        // Generate path commands
        generatePathCommands();
        initializePathBuffers();
    }

    DrawLandmarkConnections::DrawLandmarkConnections(const std::vector<std::pair<int, int>>& connections, const PathDrawingStyles& styles, DrawBufferLoadingType loading_type, bool optimize_commands)
        : DrawModeBase(styles, loading_type), _connections(connections), _optimize_commands(optimize_commands) {

        // Generate path commands
        generatePathCommands();
        initializePathBuffers();
    }

    DrawLandmarkConnections::~DrawLandmarkConnections() {
    }

    void DrawLandmarkConnections::generatePathCommands() {
        // Prepare facemesh drawing commands
        int first_point_val = -1;
        std::set<std::pair<int, int>> unique_lines;
        for (size_t i = 0; i < _connections.size(); i++) {
            if (_optimize_commands) {
                // Check if line is already drawn (both directions)
                if (unique_lines.find(_connections[i]) != unique_lines.end() || unique_lines.find(std::make_pair(_connections[i].second, _connections[i].first)) != unique_lines.end()) {
                    first_point_val = -1; // Reset first point to avoid incorrect CLOSE_PATH
                    continue; // Skip duplicate line
                }
                unique_lines.insert(_connections[i]);
            }

            /* Close path ? */
            if (_connections[i].second == first_point_val) {
                _path_command_point_idx.path_commands.push_back(VG_CLOSE_PATH);
                first_point_val = -1;
            }
            /* Continue path ? (C standard guaranteed that cond_2 is not evaluated if cond_1 is false due to short-circuit evaluation) */
            /* Also to continue path first_point_val must not be -1 */
            else if (i != 0 && _connections[i].first == _connections[i-1].second && first_point_val != -1) {
                _path_command_point_idx.path_commands.push_back(VG_LINE_TO_ABS);
                // Save point
                _path_command_point_idx.point_indexes.push_back(IndexCoordinate(_connections[i].second));
            } 
            /* Start new path ? */
            else {
                _path_command_point_idx.path_commands.push_back(VG_MOVE_TO_ABS);
                _path_command_point_idx.path_commands.push_back(VG_LINE_TO_ABS);
                first_point_val = _connections[i].first;
                // Save points
                _path_command_point_idx.point_indexes.push_back(IndexCoordinate(_connections[i].first));
                _path_command_point_idx.point_indexes.push_back(IndexCoordinate(_connections[i].second));
            }
        }
        std::cout << "Generated " << _connections.size() << " landmark connection path_commands." << std::endl;
    }

    /* DrawLandmarkPoints */
    DrawLandmarkPoints::DrawLandmarkPoints(unsigned int nb_points)
        : DrawModeBase(), _nb_points(nb_points) {

        // Generate path commands
        generatePathCommands();
        initializePathBuffers();
    }

    DrawLandmarkPoints::DrawLandmarkPoints(unsigned int nb_points, const PathDrawingStyles& styles, DrawBufferLoadingType loading_type)
        : DrawModeBase(styles, loading_type), _nb_points(nb_points) {

        // Generate path commands
        generatePathCommands();
        initializePathBuffers();
    }

    void DrawLandmarkPoints::generatePathCommands() {
        // Prepare drawing commands
        for (unsigned int i = 0; i < _nb_points; i++) {
            /* Move to */
            _path_command_point_idx.path_commands.push_back(VG_MOVE_TO_ABS);
            _path_command_point_idx.point_indexes.push_back(IndexCoordinate(i, IndexAxisMode::ID_X_Y, 0.0f, -(_path_drawing_styles.line_width / 2.0f))); // Offset by half line width for better centering

            /* Line */
            _path_command_point_idx.path_commands.push_back(VG_LINE_TO_ABS);    //TBD implement VG_HLINE_TO_ABS 
            _path_command_point_idx.point_indexes.push_back(IndexCoordinate(i, IndexAxisMode::ID_Y, 0.0f, _path_drawing_styles.line_width / 2.0f));
        }
        std::cout << "Generated " << _nb_points << " landmark point path_commands." << std::endl;
    }

    DrawLandmarkPoints::~DrawLandmarkPoints() {
    }

} // namespace drawing_utils
