# meta-mylayer/recipes-examples/yolo-uat/yolo-uat_1.0.bb
SUMMARY = "YOLOv2-COCO model inference pipeline sample program"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# Allow BitBake to find the project sources in the recipe directory
FILESEXTRAPATHS:prepend := "${THISDIR}:"

# Keep the CMake project root and src/ under one source root
SRC_URI = "file://CMakeLists.txt file://src/"
S = "${WORKDIR}"
OECMAKE_SOURCEPATH = "${S}"

# Use CMake build system
inherit cmake

# Runtime dependencies for Di1Media display/camera and A3000 inference
DEPENDS = "liba3000 libdi1media"
RDEPENDS:${PN} = "liba3000 libdi1media"

# Package installs /usr/bin/yolo-uat
FILES:${PN} = "${bindir}/yolo-uat"

COMPATIBLE_MACHINE = "icatch-v9-dualos"