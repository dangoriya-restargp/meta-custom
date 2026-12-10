# meta-mylayer/recipes-examples/yolov2-coco/yolov2-coco_1.0.bb
SUMMARY = "YOLOv2-COCO Demo Application"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# Allow BitBake to find the project sources in the recipe directory
FILESEXTRAPATHS:prepend := "${THISDIR}:"

# Keep the CMake project root, src/, and common/ under one source root.
SRC_URI = "file://CMakeLists.txt file://src/ file://common/"
S = "${WORKDIR}"
OECMAKE_SOURCEPATH = "${S}"

# Use CMake build system (like myapp)
inherit cmake

# No EXTRA_OECMAKE needed - cmake class handles cross-compilation automatically

# Dependencies
DEPENDS = "liba3000 libdi1media"
RDEPENDS:${PN} = "liba3000 libdi1media"

# Package installs /usr/bin/yolov2-coco
FILES:${PN} = "${bindir}/yolov2-coco"

COMPATIBLE_MACHINE = "icatch-v9-dualos"
