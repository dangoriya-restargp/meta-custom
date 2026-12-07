# meta-mylayer/recipes-examples/myapp/myapp_1.0.bb
SUMMARY = "My Custom Application"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# ============================================================
# SRC_URI OPTIONS (choose ONE):
# ------------------------------------------------------------
# Option 1: Separate repo (best for reusable/shared app)
# SRC_URI = "git://github.com/YOURUSER/myapp.git;protocol=https;branch=main"
# S = "${WORKDIR}/git"
# SRCREV = "${AUTOREV}"
#
# Option 2: Local source NEXT TO RECIPE (file://) — USED HERE
#   Source lives in: meta-mylayer/recipes-examples/myapp/src/
#   KAS clones the repo, so source is already there — no extra fetch needed
SRC_URI = "file://src/"
S = "${WORKDIR}/src"
# ============================================================

FILESEXTRAPATHS:prepend := "${THISDIR}:"

# Choose your build system: cmake, meson, autotools, or plain make
inherit cmake

# NO do_install() NEEDED - inherit cmake provides it automatically
# It runs: cmake --install ${B} --prefix ${D}
# Which uses your CMakeLists.txt: install(TARGETS myapp DESTINATION bin)

# Package name (used in IMAGE_INSTALL)
PACKAGES = "${PN} ${PN}-dbg"
FILES:${PN} = "${bindir}/myapp"
# ${PN}-dbg automatically gets ${bindir}/.debug, ${libdir}/.debug, etc.
