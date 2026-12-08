# Third-party attribution (NOTICE) — Di1 PP-YOLOE demo

This demo runs one third-party neural-network model, converted to the A3000
`.bin` format. It permits commercial use; attribution obligations are below.

## Detector — PP-YOLOE+_s (Apache-2.0)

`ppyoloe_s.fp16.bin` is an A3000 conversion of **PP-YOLOE+_s** from Baidu
**PaddleDetection** (`ppyoloe_plus_crn_s_80e_coco`), exported to ONNX with
`paddle2onnx` (`exclude_nms=True`) and converted with the A3000 offline converter.

- Upstream: https://github.com/PaddlePaddle/PaddleDetection
  (config `configs/ppyoloe/ppyoloe_plus_crn_s_80e_coco.yml`)
- Paper: *PP-YOLOE: An evolved version of YOLO* (arXiv:2203.16250)
- License: **Apache License 2.0 — commercial use permitted.**
- Weights: `ppyoloe_plus_crn_s_80e_coco.pdparams`
  (`https://paddledet.bj.bcebos.com/models/ppyoloe_plus_crn_s_80e_coco.pdparams`),
  pretrained on COCO (train2017). PaddleDetection and its released model weights
  are distributed under Apache-2.0.
- Obligations for a shipping commercial product:
  - Apache-2.0 requires attribution — ship the Apache-2.0 LICENSE text and a
    NOTICE crediting the PaddlePaddle / PaddleDetection authors (this file).
  - Retain the copyright and license notices from PaddleDetection in any
    redistribution of the model or derived artifacts.
  - Archive the evidence (the PaddleDetection LICENSE and the PP-YOLOE+ model
    entry / weights URL) alongside the shipped artifact.

## Class labels — COCO

The 80 on-screen class names are the standard **COCO** object categories, drawn
from the built-in `g_label_names_coco` table in `common/`.

## App code

The application source in this folder is original work by Digital Media
Professionals Inc. (see each source file header). It is **not** derived from any
AGPL-licensed source; the PP-YOLOE+ algorithm it implements comes from
PaddleDetection under **Apache-2.0** (credited above). The demo framework it
builds on (`common/`, sibling demos) is © Digital Media Professionals Inc.
