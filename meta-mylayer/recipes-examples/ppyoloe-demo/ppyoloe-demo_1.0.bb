SUMMARY = "PP-YOLOE Demo Application"
LICENSE = "CLOSED"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

# Allow BitBake to find src/ and common/ in the recipe directory (bypasses OVERRIDE paths)
FILESEXTRAPATHS:prepend := "${THISDIR}:"

# Fetch BOTH src/ and common/ from recipe directory
SRC_URI = "file://src/ file://common/"
S = "${WORKDIR}/src"

DEPENDS = "liba3000 libdi1media"
RDEPENDS:${PN} = "liba3000 libdi1media"

# Pass Yocto toolchain/flags to Makefile
EXTRA_OEMAKE = "\
    CC='${CC}' \
    CXX='${CXX}' \
    AR='${AR}' \
    STRIP=':' \
    CFLAGS='${CFLAGS} ${CPPFLAGS}' \
    CXXFLAGS='${CXXFLAGS} ${CPPFLAGS}' \
    LDFLAGS='${LDFLAGS}' \
    STAGING_DIR='${STAGING_DIR_TARGET}' \
"

do_compile() {
    # Run make in ${S} (which is ${WORKDIR}/src)
    oe_runmake ${EXTRA_OEMAKE}
}

do_install() {
    install -d ${D}${bindir}
    # Install as ppyoloe-demo (different from example-a3000's ppyoloe)
    install -m 0755 ${S}/ppyoloe ${D}${bindir}/ppyoloe-demo
}

# Package installs /usr/bin/ppyoloe-demo (not ppyoloe)
FILES:${PN} = "${bindir}/ppyoloe-demo"

COMPATIBLE_MACHINE = "icatch-v9-dualos"