cmake_minimum_required(VERSION 3.10)
project(yolo-uat VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# Yocto SDK Detection
# ---------------------------------------------------------------------------
# The Yocto SDK provides cross-compilation toolchain and target libraries
# CMAKE_SYSROOT is set by the SDK environment script
# PKG_CONFIG_SYSROOT_DIR is an alternative environment variable
if(CMAKE_SYSROOT)
    set(YOCTO_SYSROOT "${CMAKE_SYSROOT}")
elseif(DEFINED ENV{PKG_CONFIG_SYSROOT_DIR})
    set(YOCTO_SYSROOT "$ENV{PKG_CONFIG_SYSROOT_DIR}")
else()
    message(FATAL_ERROR
        "A Yocto SDK or BitBake cross-build is required; no target sysroot was found.\n"
        "Source the SDK environment script first:\n"
        "  source /opt/poky/3.4/environment-setup-aarch64-poky-linux")
endif()

message(STATUS "Yocto sysroot: ${YOCTO_SYSROOT}")

# ---------------------------------------------------------------------------
# Find Di1Media Library (cv_mem, cv_image, capture, drm_plane)
# ---------------------------------------------------------------------------
# Di1Media provides: CMA memory, camera capture, display, image processing
find_path(DI1MEDIA_INCLUDE_DIR
    NAMES vgaux.h cv_mem.h cv_image.h capture.h drm_plane.h
    PATHS "${YOCTO_SYSROOT}/usr/include/di1media"
    NO_DEFAULT_PATH
)

find_library(DI1MEDIA_LIBRARY
    NAMES di1media
    PATHS "${YOCTO_SYSROOT}/usr/lib" "${YOCTO_SYSROOT}/lib"
    NO_DEFAULT_PATH
)

# ---------------------------------------------------------------------------
# Find libdrm (for DRM/KMS display)
# ---------------------------------------------------------------------------
find_path(DRM_INCLUDE_DIR
    NAMES drm/drm.h
    PATHS "${YOCTO_SYSROOT}/usr/include/libdrm" "${YOCTO_SYSROOT}/usr/include"
    NO_DEFAULT_PATH
)

find_library(DRM_LIBRARY
    NAMES drm
    PATHS "${YOCTO_SYSROOT}/usr/lib" "${YOCTO_SYSROOT}/lib"
    NO_DEFAULT_PATH
)

find_path(A3000_INCLUDE_DIR
    NAMES a3000_inferencer.h
    PATHS "${YOCTO_SYSROOT}/usr/include"
    NO_DEFAULT_PATH
)

find_library(A3000_LIBRARY
    NAMES a3000
    PATHS "${YOCTO_SYSROOT}/usr/lib" "${YOCTO_SYSROOT}/lib"
    NO_DEFAULT_PATH
)

find_library(A3000_INFERENCER_LIBRARY
    NAMES a3000_inferencer
    PATHS "${YOCTO_SYSROOT}/usr/lib" "${YOCTO_SYSROOT}/lib"
    NO_DEFAULT_PATH
)

# ---------------------------------------------------------------------------
# Verify all dependencies found
# ---------------------------------------------------------------------------
if(NOT DI1MEDIA_INCLUDE_DIR OR NOT DI1MEDIA_LIBRARY OR NOT DRM_INCLUDE_DIR OR NOT DRM_LIBRARY
   OR NOT A3000_INCLUDE_DIR OR NOT A3000_LIBRARY OR NOT A3000_INFERENCER_LIBRARY)
    message(FATAL_ERROR
        "Required development files not found in ${YOCTO_SYSROOT}\n"
        "DI1MEDIA_INCLUDE_DIR: ${DI1MEDIA_INCLUDE_DIR}\n"
        "DI1MEDIA_LIBRARY: ${DI1MEDIA_LIBRARY}\n"
        "DRM_INCLUDE_DIR: ${DRM_INCLUDE_DIR}\n"
        "DRM_LIBRARY: ${DRM_LIBRARY}\n"
        "Make sure libdi1media and libdrm are installed in the SDK")
endif()

message(STATUS "Found Di1Media: ${DI1MEDIA_INCLUDE_DIR}")
message(STATUS "Found DRM: ${DRM_INCLUDE_DIR}")

# ---------------------------------------------------------------------------
# Build Executable
# ---------------------------------------------------------------------------
# Only main.cpp - no YOLO, no inference, no complex pipeline
add_executable(yolo-uat
    src/main.cpp
    src/yolo_detector.cpp
)

# Include directories
target_include_directories(yolo-uat PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${DI1MEDIA_INCLUDE_DIR}"
    "${DRM_INCLUDE_DIR}"
    "${A3000_INCLUDE_DIR}"
)

# Compile definitions
target_compile_definitions(yolo-uat PRIVATE
    USE_DI1          # Use Di1Media library
    WITH_ML
    WITHOUT_OPENCV   # No OpenCV dependency
)

# Link libraries
target_link_libraries(yolo-uat PRIVATE
    "${DI1MEDIA_LIBRARY}"
    "${DRM_LIBRARY}"
    "${A3000_LIBRARY}"
    "${A3000_INFERENCER_LIBRARY}"
    pthread          # For std::thread, std::atomic
)

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS yolo-uat DESTINATION bin)