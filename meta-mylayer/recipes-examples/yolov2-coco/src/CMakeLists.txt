cmake_minimum_required(VERSION 3.10)
project(yolov2-coco LANGUAGES CXX)

# C++14 standard (required for A3000 SDK)
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Project version
set(PROJECT_VERSION "1.0.0")

# ============================================================
# Build configuration options
# ============================================================
option(BUILD_SHARED_LIBS "Build shared libraries" OFF)
option(ENABLE_DEBUG "Enable debug build" ON)

# Set default build type if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose build type" FORCE)
endif()

# ============================================================
# Compiler flags
# ============================================================
# Warning flags
set(COMMON_WARNING_FLAGS "-Wall -Wextra -Wpedantic")
if(ENABLE_DEBUG)
    set(COMMON_WARNING_FLAGS "${COMMON_WARNING_FLAGS} -Werror")
endif()

# Add warning flags to both C and C++
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${COMMON_WARNING_FLAGS}")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${COMMON_WARNING_FLAGS}")

# Disable -Werror for common files (they have existing warnings)
set(COMMON_NO_WERROR_FLAGS "-Wall -Wextra -Wpedantic -Wno-error")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${COMMON_NO_WERROR_FLAGS}")

# Debug/Release specific flags
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0 -DDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")

# ============================================================
# Include directories
# ============================================================
# Local includes
include_directories(${CMAKE_CURRENT_SOURCE_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../common)

# System includes from Yocto sysroot (set up by cmake class)
# libdi1media headers (cv_image.h, vgaux.h, etc.)
include_directories(${CMAKE_SYSROOT}/usr/include/di1media)
# libdrm headers (needed by di1media)
include_directories(${CMAKE_SYSROOT}/usr/include/libdrm)
# a3000 headers
include_directories(${CMAKE_SYSROOT}/usr/include)

# ============================================================
# Source files
# ============================================================
set(SOURCES
    main.cpp
    yolov2_coco.cpp
    yolov2_coco_config.cpp
    # Common utilities (from common/)
    ../common/inference_common.cpp
    ../common/model_config.cpp
    ../common/drawing_utils.cpp
    ../common/utils.cpp
    ../common/time_logger.cpp
)

# ============================================================
# Create executable
# ============================================================
add_executable(yolov2-coco ${SOURCES})

# Link libraries - Yocto's cmake class sets up library search paths via sysroot
# Just use library names directly
target_link_libraries(yolov2-coco PRIVATE
    di1media
    a3000
    a3000_inferencer
    pthread
)

# Compile definitions for A3000/YOLOv2-COCO
target_compile_definitions(yolov2-coco PRIVATE
    USE_DI1
    WITH_ML
    WITHOUT_OPENCV
)

# ============================================================
# Install target
# ============================================================
install(TARGETS yolov2-coco DESTINATION bin)

# ============================================================
# Development helper: generate compile_commands.json for VS Code
# ============================================================
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ============================================================
# Custom targets for development
# ============================================================
# Target to copy default config file to build directory
add_custom_target(copy_config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/yolov2-coco.yaml
        ${CMAKE_CURRENT_BINARY_DIR}/yolov2-coco.yaml
    COMMENT "Copying default config file to build directory"
)

# Make copy_config run before build
add_dependencies(yolov2-coco copy_config)

# Target to run the application (for native builds)
add_custom_target(run
    COMMAND ${CMAKE_CURRENT_BINARY_DIR}/yolov2-coco --help
    DEPENDS yolov2-coco
    COMMENT "Running yolov2-coco with --help"
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)

# Print summary
message(STATUS "==========================================")
message(STATUS "Project: ${PROJECT_NAME} v${PROJECT_VERSION}")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "C++ standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "==========================================")