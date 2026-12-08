# PP-YOLOE+_s Object Detection Application

This application performs real-time object detection using **PP-YOLOE+_s** (COCO 80-class) models optimized for the A3000 inference engine. It supports multi-model comparison with automatic session switching.

## Prerequisites

### Model Preparation

Before running the PP-YOLOE application, you need to convert your PP-YOLOE+_s model to A3000-compatible format using the model converter tool.

**Important**: The model must be converted using the model_converter tool. Please follow the instructions in `pctool/model_converter/README.md` for detailed conversion steps.

### Model Quantization (Optional)

To improve inference speed, you can quantize the converted models using the model_converter tool. Refer to the model_converter documentation for instructions on how to perform quantization.

### Hardware Requirements

- A3000 inference engine
- Compatible camera (for camera mode) or input images (for image mode)

## Usage

### Basic Usage

```bash
# Run with camera input (default)
ppyoloe <model_path>

# Run with --nb flag
ppyoloe --nb <model_path>

# Multi-model A/B comparison
ppyoloe --nb model1.bin --nb model2.bin

# Show help
ppyoloe --help
```

### Command Line Options

#### Required Arguments
- `<model_path>` - Path to the converted A3000 model binary file

#### Model Options
- `--nb <path[:name]>` - Model path (repeatable for multi-model comparison). Optionally append `:display_name` to specify a custom display name.
- `--confidence <f>` - Confidence threshold (default: 0.3)
- `--iou <f>` - IoU threshold (default: 0.45)
- `--session-switch-interval <f>` - Model switching interval in seconds (default: 5.0)

#### Info Display Options

Control which information items are displayed on the output:

- `--info-all` - Display all info items
- `--info-none` - Display no info items
- `--info-fps` / `--no-info-fps` - Display/hide FPS (default: ON)
- `--info-inference` / `--no-info-inference` - Display/hide inference time (default: ON)
- `--info-memory` / `--no-info-memory` - Display/hide memory footprint (default: OFF)
- `--info-dram` / `--no-info-dram` - Display/hide DRAM access (default: OFF)
- `--info-dram-per-frame` / `--no-info-dram-per-frame` - Display/hide DRAM per-frame access (default: OFF)
- `--info-temperature` / `--no-info-temperature` - Display/hide temperature (default: OFF)
- `--info-title` / `--no-info-title` - Display/hide title (default: ON)

## Multi-Model Comparison

When multiple models are specified with `--nb`, the application automatically switches between them at a configurable interval. This allows real-time A/B comparison of different model variants (e.g., FP16 vs INT8 quantization).

Note: each additional model requires more CMA memory because all sessions are loaded at the same time. If model loading fails in multi-model mode, please expand the CMA region and try again.

In multi-model mode:
- The currently active model is highlighted in yellow in the info display.
- Each model's inference time and DRAM access values are displayed simultaneously for easy comparison.
- Inactive models retain their last measured values.

### Display Name

You can specify a custom display name for each model using a colon separator:

```bash
ppyoloe --nb model_fp16.bin:FP16 --nb model_int8.bin:INT8
```

If no display name is specified, the filename is used.

## Examples

```bash
# Basic camera mode with default settings
ppyoloe model.bin

# Camera mode with custom confidence threshold
ppyoloe model.bin --confidence 0.5

# Compare FP16 vs INT8 quantization with custom names
# (the bundled model archive ships ppyoloe_s.int8.bin only; the fp16 and
#  W4nfA8i binaries have to be produced with the PP-YOLOE+_s ConvertGuide)
ppyoloe --nb ppyoloe_s.fp16.bin:FP16 --nb ppyoloe_s.int8.bin:INT8

# Compare three models with 3-second switch interval
ppyoloe --nb ppyoloe_s.fp16.bin --nb ppyoloe_s.int8.bin --nb ppyoloe_s.W4nfA8i.bin --session-switch-interval 3

# Camera mode with all info displayed
ppyoloe model.bin --info-all
```

## Post-Processing Notes

The demo uses a **single-input** ONNX (`exclude_nms=True`) with the box decode baked in, so the network takes just the image and emits **two** output tensors:

| tensor   | shape         | meaning                                         |
|----------|---------------|-------------------------------------------------|
| `boxes`  | `[1,8400,4]`  | `x1,y1,x2,y2` in model-input (640) scale        |
| `scores` | `[1,80,8400]` | per-class probabilities (channel-major)         |

The app resolves the two outputs at runtime by shape, so it is robust to node ordering and to row-major (`[1,N,K]`) vs channel-major (`[1,K,N]`) layout. It applies the confidence threshold and per-class NMS, then maps boxes back to the source frame.

Preprocessing differs slightly from other demos:
- **Normalization**: `normalized = pixel / 255` (`NormalizeImage mean=[0,0,0] std=[1,1,1]` with `is_scale`).
- **Channel order**: PP-YOLOE is **RGB** and the A3000 HW preprocessor emits RGB planar, so there is **no R/B plane swap**.
- **Resize**: PP-YOLOE natively stretches, but the app **letterboxes** (the HW preprocessor cannot stretch a non-square source) and reverses it when drawing. The small letterbox-vs-stretch mismatch does not affect on-device detection quality.

## Model Conversion

To convert your PP-YOLOE+_s ONNX model for A3000 compatibility:

1. Navigate to the model converter directory
2. Follow the instructions in `pctool/model_converter/README.md`
3. Use the converted `.bin` file as the `<model_path>` argument

## License And Notice

The application source is © Digital Media Professionals Inc. (see each source
file header). Upstream model attribution is documented separately:

- [NOTICE.md](NOTICE.md) - Third-party model provenance and upstream license notes (PP-YOLOE+_s is Apache-2.0)

If you redistribute the application or the bundled model assets, keep `NOTICE.md`
with the distribution.

## Performance Tips

- **Use Quantized Models**: Use quantized models instead of Float models to significantly improve FPS performance.
- **Multi-Model Comparison**: Use the multi-model mode to quickly compare inference speed and DRAM usage across different quantization levels.
