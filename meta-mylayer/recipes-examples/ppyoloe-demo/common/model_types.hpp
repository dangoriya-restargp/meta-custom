/* Copyright (c) 2025 Digital Media Professionals Inc. All rights reserved. */
#pragma once

#include <cstdint>

enum DetectionType {
    DetectionTypeTopLeftCornerSize = 0, // Top-left corner and size (x, y, w, h)
    DetectionType2Corners, // Two corners (x1, y1, x2, y2)
    DetectionTypeCenterSize,    // Center point and size (x, y, w, h)
};

struct TopLeftCorner {
    float x, y, w, h;
};

struct BoundingBox {
    union {
        struct {
            float x1, y1, x2, y2;
        } two_corners;
        struct {
            float x, y, w, h;
        } one_point_size;
        TopLeftCorner top_left;
    };
    DetectionType detectType;
    float score;
    int label;
    /* Rotation in radians to apply around the union's center to get the true quad. 
    Default 0 == axis-aligned (existing behavior). */
    float angle_rad = 0.0f;
};

struct FaceFeatures {
    TopLeftCorner roiBox;
    std::vector<float> landmarks; // 3D points (x, y, z, ...)
    float faceProbability;
    float blenshape;
};
