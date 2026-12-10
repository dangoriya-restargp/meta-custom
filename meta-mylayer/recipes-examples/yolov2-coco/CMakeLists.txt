cmake_minimum_required(VERSION 3.10)
project(yolov2-coco VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_SYSROOT)
    set(YOCTO_SYSROOT "${CMAKE_SYSROOT}")
elseif(DEFINED ENV{PKG_CONFIG_SYSROOT_DIR})
    set(YOCTO_SYSROOT "$ENV{PKG_CONFIG_SYSROOT_DIR}")
else()
    message(FATAL_ERROR
        "A Yocto SDK or BitBake cross-build is required; no target sysroot was found.")
endif()

find_path(DI1MEDIA_INCLUDE_DIR
    NAMES vgaux.h
    PATHS "${YOCTO_SYSROOT}/usr/include/di1media"
    NO_DEFAULT_PATH
)
find_path(A3000_INCLUDE_DIR
    NAMES a3000_inferencer.h
    PATHS "${YOCTO_SYSROOT}/usr/include"
    NO_DEFAULT_PATH
)
find_library(DI1MEDIA_LIBRARY
    NAMES di1media
    PATHS "${YOCTO_SYSROOT}/usr/lib" "${YOCTO_SYSROOT}/lib"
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

if(NOT DI1MEDIA_INCLUDE_DIR OR NOT A3000_INCLUDE_DIR OR
   NOT DI1MEDIA_LIBRARY OR NOT A3000_LIBRARY OR NOT A3000_INFERENCER_LIBRARY)
    message(FATAL_ERROR
        "Required di1media/A3000 development files were not found in ${YOCTO_SYSROOT}")
endif()

add_executable(yolov2-coco
    src/main.cpp
    src/yolov2_coco.cpp
    src/yolov2_coco_config.cpp
    common/inference_common.cpp
    common/model_config.cpp
    common/drawing_utils.cpp
    common/utils.cpp
    common/time_logger.cpp
)

target_include_directories(yolov2-coco PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/common"
    "${DI1MEDIA_INCLUDE_DIR}"
    "${A3000_INCLUDE_DIR}"
    "${YOCTO_SYSROOT}/usr/include/libdrm"
)

target_compile_definitions(yolov2-coco PRIVATE
    USE_DI1
    WITH_ML
    WITHOUT_OPENCV
)

target_link_libraries(yolov2-coco PRIVATE
    "${DI1MEDIA_LIBRARY}"
    "${A3000_LIBRARY}"
    "${A3000_INFERENCER_LIBRARY}"
    pthread
)

add_custom_target(copy_config
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/src/yolov2-coco.yaml"
        "${CMAKE_CURRENT_BINARY_DIR}/yolov2-coco.yaml"
    COMMENT "Copying default config file to build directory"
)
add_dependencies(yolov2-coco copy_config)

install(TARGETS yolov2-coco DESTINATION bin)
