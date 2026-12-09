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
# Compile definitions for A3000/YOLOv2-COCO
# ============================================================
add_compile_definitions(
    USE_DI1
    WITH_ML
    WITHOUT_OPENCV
)

# ============================================================
# Include directories & dependencies
# ============================================================
# Local includes
include_directories(${CMAKE_CURRENT_SOURCE_DIR})
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../common)

# Dependencies: libdi1media, liba3000, liba3000_inferencer
# Three build scenarios:
# 1. Yocto SDK (cross-compile): PKG_CONFIG_SYSROOT_DIR points to the target sysroot
# 2. Yocto BitBake build: CMAKE_SYSROOT is set by toolchain.cmake, use sysroot paths
# 3. Native build (host): use system pkg-config

if(CMAKE_CROSSCOMPILING AND DEFINED ENV{PKG_CONFIG_SYSROOT_DIR})
    # Yocto SDK sysroots may provide the development files without pkg-config metadata.
    set(YOCTO_SDK_SYSROOT "$ENV{PKG_CONFIG_SYSROOT_DIR}")
    find_path(DI1MEDIA_INCLUDE_DIR
        NAMES vgaux.h
        PATHS "${YOCTO_SDK_SYSROOT}/usr/include/di1media"
        NO_DEFAULT_PATH
    )
    find_path(A3000_INCLUDE_DIR
        NAMES a3000_inferencer.h
        PATHS "${YOCTO_SDK_SYSROOT}/usr/include"
        NO_DEFAULT_PATH
    )
    find_library(DI1MEDIA_LIBRARY
        NAMES di1media
        PATHS "${YOCTO_SDK_SYSROOT}/usr/lib" "${YOCTO_SDK_SYSROOT}/lib"
        NO_DEFAULT_PATH
    )
    find_library(A3000_LIBRARY
        NAMES a3000
        PATHS "${YOCTO_SDK_SYSROOT}/usr/lib" "${YOCTO_SDK_SYSROOT}/lib"
        NO_DEFAULT_PATH
    )
    find_library(A3000_INFERENCER_LIBRARY
        NAMES a3000_inferencer
        PATHS "${YOCTO_SDK_SYSROOT}/usr/lib" "${YOCTO_SDK_SYSROOT}/lib"
        NO_DEFAULT_PATH
    )

    if(NOT DI1MEDIA_INCLUDE_DIR OR NOT A3000_INCLUDE_DIR OR
       NOT DI1MEDIA_LIBRARY OR NOT A3000_LIBRARY OR NOT A3000_INFERENCER_LIBRARY)
        message(FATAL_ERROR
            "Required YOLOv2 development files were not found in SDK sysroot: "
            "${YOCTO_SDK_SYSROOT}")
    endif()

    set(YOLOV2_INCLUDE_DIRS
        ${DI1MEDIA_INCLUDE_DIR}
        ${A3000_INCLUDE_DIR}
    )

    set(YOLOV2_LIBS
        ${DI1MEDIA_LIBRARY}
        ${A3000_LIBRARY}
        ${A3000_INFERENCER_LIBRARY}
        pthread
    )

elseif(CMAKE_CROSSCOMPILING AND DEFINED CMAKE_SYSROOT)
    # Yocto BitBake build - toolchain.cmake sets CMAKE_SYSROOT
    # Headers are in sysroot
    include_directories(${CMAKE_SYSROOT}/usr/include/di1media)
    include_directories(${CMAKE_SYSROOT}/usr/include/libdrm)
    include_directories(${CMAKE_SYSROOT}/usr/include)

    # Libraries found via CMAKE_FIND_ROOT_PATH
    set(YOLOV2_LIBS
        di1media
        a3000
        a3000_inferencer
        pthread
    )

else()
    # Native build (host) - use system pkg-config
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DI1MEDIA REQUIRED di1media)
    pkg_check_modules(A3000 REQUIRED a3000)
    pkg_check_modules(A3000_INFERENCER REQUIRED a3000_inferencer)

    set(YOLOV2_INCLUDE_DIRS
        ${DI1MEDIA_INCLUDE_DIRS}
        ${A3000_INCLUDE_DIRS}
        ${A3000_INFERENCER_INCLUDE_DIRS}
    )

    set(YOLOV2_LIBS
        ${DI1MEDIA_LIBRARIES}
        ${A3000_LIBRARIES}
        ${A3000_INFERENCER_LIBRARIES}
        pthread
    )
endif()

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

# Add dependency include directories
if(DEFINED YOLOV2_INCLUDE_DIRS)
    target_include_directories(yolov2-coco PRIVATE ${YOLOV2_INCLUDE_DIRS})
endif()

# Link libraries
target_link_libraries(yolov2-coco PRIVATE ${YOLOV2_LIBS})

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
if(NOT CMAKE_CROSSCOMPILING)
    add_custom_target(run
        COMMAND ${CMAKE_CURRENT_BINARY_DIR}/yolov2-coco --help
        DEPENDS yolov2-coco
        COMMENT "Running yolov2-coco with --help"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    )
endif()

# Print summary
message(STATUS "==========================================")
message(STATUS "Project: ${PROJECT_NAME} v${PROJECT_VERSION}")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "C++ standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "Cross-compiling: ${CMAKE_CROSSCOMPILING}")
if(DEFINED ENV{PKG_CONFIG_SYSROOT_DIR})
    message(STATUS "Yocto SDK: $ENV{PKG_CONFIG_SYSROOT_DIR}")
endif()
message(STATUS "==========================================")