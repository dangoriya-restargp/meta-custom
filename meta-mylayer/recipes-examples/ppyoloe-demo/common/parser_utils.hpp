/* Copyright (c) 2025-2026 Digital Media Professionals Inc. All rights reserved. */
#pragma once

#include <string>
#include <algorithm>
#include <stdexcept>

enum class ImageDumpFormat {
    JPEG,       // Default JPEG format with .jpg extension
    RAW_RGB,    // Raw RGB format with .raw extension
};

enum class InputMode {
    CAMERA,
    IMAGE,
    CAMERA_LIVE
};

// osd_dump()'s blend path: LOW = iCatCvMerge (hardware, fast); HIGH = CPU (slow, more precise;
// default).
enum class DumpQuality {
    LOW,
    HIGH,
};

/**
 * @brief Convert a DumpQuality enum value to its corresponding string representation.
 */
inline const char* dumpQualityToString(DumpQuality quality) {
    switch (quality) {
        case DumpQuality::LOW: return "low";
        case DumpQuality::HIGH: return "high";
        default: return "invalid_quality_code"; // Should not happen
    }
}

/**
 * @brief Convert a string to the corresponding DumpQuality enum value.
 * @throws std::invalid_argument if the input string does not match any known quality.
 */
inline DumpQuality stringToDumpQuality(const std::string& quality_str_raw) {
    std::string quality_str = quality_str_raw;
    std::transform(quality_str.begin(), quality_str.end(), quality_str.begin(),
                   [](unsigned char c){ return std::tolower(c); });

    if (quality_str == "low") {
        return DumpQuality::LOW;
    } else if (quality_str == "high") {
        return DumpQuality::HIGH;
    } else {
        throw std::invalid_argument("Unrecognized dump quality: " + quality_str_raw);
    }
}

/**
 * @brief Convert an ImageDumpFormat enum value to its corresponding string representation.
 * 
 * @param format The ImageDumpFormat enum value.
 * @return const char* The string representation of the enum value.
 */
inline const char* imageDumpFormatToString(ImageDumpFormat format) {
    switch (format) {
        case ImageDumpFormat::JPEG: return "jpg";
        case ImageDumpFormat::RAW_RGB: return "raw";
        default: return "invalid_format_code"; // Should not happen
    }
}

/**
 * @brief Convert a string to the corresponding ImageDumpFormat enum value.
 * 
 * @param format_str_raw The input string representing the image dump format.
 * @return ImageDumpFormat The corresponding enum value.
 * @throws std::invalid_argument if the input string does not match any known format.
 */
inline ImageDumpFormat stringToImageDumpFormat(const std::string& format_str_raw) {
    std::string format_str = format_str_raw;
    // Convert to lowercase for case-insensitive matching
    std::transform(format_str.begin(), format_str.end(), format_str.begin(),
                   [](unsigned char c){ return std::tolower(c); });

    if (format_str == "raw") {   // Handle "raw" as an alias for raw RGB format
        return ImageDumpFormat::RAW_RGB;
    } else if (format_str == "jpg" || format_str == "jpeg") { // Handle common aliases
        return ImageDumpFormat::JPEG;
    } else {
        throw std::invalid_argument("Unrecognized image dump format: " + format_str_raw);
    }
}

/**
 * @brief Convert an InputMode enum value to its string representation.
 * 
 * @param mode The InputMode enum value.
 * @return const char* The string representation of the input mode.
 */
inline const char* input_mode_to_string(InputMode mode) {
    switch (mode) {
        case InputMode::IMAGE:        return "image";
        case InputMode::CAMERA_LIVE:  return "camera-live";
        case InputMode::CAMERA:       
        default: return "camera";
    }
}

/**
 * @brief Convert a string to the corresponding InputMode enum value.
 * 
 * @param mode_str The input string representing the input mode.
 * @return InputMode The corresponding enum value.
 */
inline InputMode input_mode_from_string(const std::string& mode_str) {
    if (mode_str == "image") return InputMode::IMAGE;
    if (mode_str == "camera") return InputMode::CAMERA;
    if (mode_str == "camera-live") return InputMode::CAMERA_LIVE;
    throw std::invalid_argument("Unrecognized input mode: " + mode_str);
}
