### Overview

This `yolo-uat`, a camera-based object detection sample program for the Di1-Development Kit.

The program uses:

- DMP A3000 NPU
- Di1Media camera and display libraries
- Board camera `/dev/video0`
- YOLOv2-COCO FP16 model
- DRM primary and OSD planes
- VG AUX for labels and bounding boxes

The primary objective of this sample program is to help users understand and verify the preprocessing and postprocessing pipelines within an inference program. It also serves to validate the integrated operation of several DMP components: DMP CMA memory, camera capture, A3000 inference, DRM display, and the VG AUX library.

---

## Prerequisites

### 1. YOLOv2-COCO model

The model was downloaded from:

- [YOLOv2-COCO in ONNX Model Zoo](https://github.com/onnx/models/tree/refs/heads/main/validated/vision/object_detection_segmentation/yolov2-coco)

Model input/output:

```text
Input:  [1, 3, 416, 416], FP16
Output: [1, 425, 13, 13], FP16
```

Here:

- `425 = 5 anchors × (5 values + 80 COCO classes)`
- `13 × 13` is the YOLO grid
- 5 values contain: `tx`, `ty`, `tw`, `th`, and objectness

### 2. Model conversion

The ONNX model was converted for the A3000 NPU using the DMP conversion tool:

```sh
./a3000conv --opmode export \
  --model-input yolov2.onnx \
  --model-output ./yolov2_export/
```

Conversion guide:

- [DMPDI1: YOLO Model Conversion Guide for Di1-SoM](https://ooortcloud.backlog.com/alias/wiki/5843081)

This implementation uses the **non-quantized FP16 baseline model**.

**Run the application with:**

```sh
yolo-uat yolov2.bin
```

---

# Program Workflow

```text
┌──────────────┐
│ Board Camera │
└──────┬───────┘
       │ ICA1 frame
       ▼
┌──────────────┐
│ Preprocess   │ → 416×416 RGB FP16
└──────┬───────┘
       │
       ▼
┌──────────────┐
│ A3000 NPU    │ → [1,425,13,13]
└──────┬───────┘
       │
       ▼
┌──────────────┐
│ Postprocess  │ → Boxes, classes, confidence
└──────┬───────┘
       │
       ▼
┌──────────────┐
│ DRM + VG AUX │ → Camera, boxes, labels
└──────────────┘
```

## Step 1: Initialize kernel modules

NPU and OpenVG features need their DMP provided kernel modules (driver):

```sh
modprobe a3000
modprobe dmpvgkm
```

- `a3000` is used for A3000 inference.
- `dmpvgkm` is used by VG AUX for OSD rendering.

## Step 2: Initialize CMA memory

CMA provides physically contiguous memory shared by CPU and hardware.

CMA memory is used for:

- Camera buffers
- Primary video plane
- OSD and alpha planes
- A3000 input tensor
- A3000 output tensor

## Step 3: Open the camera

The board camera is opened from `/dev/video0`:

```text
Format: ICA1
Size:   1920×1088
Buffers: 4
```

The camera frame is copied to the DRM primary plane for display.

## Step 4: Load the YOLOv2 model

The application loads the converted network:

```cpp
inferencer->inference_session(model_path);
```

It reads the model input/output shape, type, and required memory size.

## Step 5: Preprocess the camera frame

The camera frame is:

1. Converted to RGB
2. Resized to 416×416
3. Converted to RGB planar layout
4. Normalized to FP16 values from `0.0` to `1.0`

The result is written directly into the A3000 input CMA buffer.

## Step 6: Run A3000 inference

The application calls:

```cpp
inferencer->run(input_nodes, output_nodes);
```

The NPU writes its result into the external output CMA buffer.

## Step 7: Decode YOLOv2 output

The `[1,425,13,13]` output is processed over:

- 13×13 grid cells
- 5 anchors
- 80 COCO classes

For every candidate, the program decodes:

- Box center
- Box width
- Box height
- Objectness
- Best class
- Confidence

## Step 8: Apply confidence filtering

A detection is kept only when:

```text
objectness × class_probability ≥ confidence_threshold
```

Default threshold:

```text
0.25
```

## Step 9: Apply NMS

NMS removes duplicate bounding boxes for the same object.

It is applied separately for each COCO class.

Default IoU threshold:

```text
0.45
```

## Step 10: Map and draw detections

The detected 416×416 model coordinates are mapped to:

```text
416×416 model
  → 1920×1088 camera
  → 1280×720 OSD
```

VG AUX draws:

- Green or cyan rectangular border
- COCO class name
- Confidence percentage
- Application title
- FPS

Finally, the primary, OSD, and alpha planes are committed together through `SceneManager`.

---

# Important Notes

- **Use the correct anchors.** Wrong anchors create incorrect box sizes.

  This application uses the official YOLOv2-COCO anchors:

  ```text
  0.57273 × 0.677385
  1.87446 × 2.06253
  3.33843 × 5.47434
  7.88282 × 3.52778
  9.77052 × 9.16828
  ```

  Anchor reference:

  - [YOLOv2 Darknet configuration](https://raw.githubusercontent.com/pjreddie/darknet/master/cfg/yolov2.cfg)
  - [Official ONNX YOLOv2-COCO model information](https://github.com/onnx/models/tree/refs/heads/main/validated/vision/object_detection_segmentation/yolov2-coco)

- **Use the correct preprocessing.** This implementation stretches the source image to `416×416`, BGR→RGB, then normalizes pixels to `0.0–1.0`.

- **Use the correct class calculation.** Objectness uses sigmoid, but 80 class values use softmax.

- **Use the correct output layout.** The output must be interpreted as `[1,425,13,13]`.

- **Apply NMS per class.** This removes duplicate detections while preserving overlapping objects of different classes.

- **Always release camera frames.** A frame must be returned to V4L2 after preprocessing, inference, display copy, and OSD drawing.

- **Check coordinate mapping carefully.** Model coordinates must be converted to camera coordinates and then to OSD coordinates.

- **Use model-specific postprocessing.** Other YOLO versions may use different anchors, output layouts, confidence rules, or box formats.

---

# Test Result

The program has been tested on the Di1-Development Kit.

Verified behavior:

- Camera preview is displayed correctly
- A3000 inference runs successfully
- YOLOv2-COCO objects are detected
- Bounding boxes and labels are visible
- FPS is displayed in the OSD
- Complete application FPS is around 20 FPS

---

# Source Code

The source code is included in the `meta-custom` repository:

- Repository: https://github.com/dangoriya-restargp/meta-custom
- Project path:

```text
meta-mylayer/recipes-examples/yolo-uat
```

The sample is intended as a simple reference for understanding the camera-to-A3000-to-monitor object-detection pipeline.