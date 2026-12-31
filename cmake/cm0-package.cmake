# SPDX-License-Identifier: MIT
#
# .deb packaging for the CardputerZero (device / fbdev build): CPack DEB
# generator, install prefix /usr, binary -> /usr/bin, .desktop -> APPLaunch's app dir
# (generated from a template via configure_file). One binary + one .desktop.
#
# Build the package (on the Pi, after a device configure+build):
#   cmake --build build-dev -j1 && ( cd build-dev && cpack )
# Output: dist/zero-cw-keyer_<version>-<rev>_arm64.deb
# Install: sudo dpkg -i dist/zero-cw-keyer_*.deb  (launch from the APPLaunch
#          menu; or: sudo systemctl restart APPLaunch.service)

include(GNUInstallDirs)

set(APP_DISPLAY_NAME        "CW Keyer" CACHE STRING "Launcher/menu name")
set(APP_PACKAGE_DESCRIPTION "CW (Morse) key/paddle reader, decoder, sidetone and USB keyer on the LCD"
    CACHE STRING "Package summary")
set(APP_DEBIAN_REVISION     "1"     CACHE STRING "Debian package revision")
set(APP_DEBIAN_ARCHITECTURE "arm64" CACHE STRING "Debian package architecture")
set(APP_MAINTAINER          "madgooselabs <madgooselabs@users.noreply.github.com>"
    CACHE STRING "Debian package maintainer")

# Generate the .desktop from the template (@PLACEHOLDER@ substitution).
set(APP_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/package")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/templates/zero-cw-keyer.desktop.in"
    "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
    @ONLY
)

# Our files go in the "app" component so FetchContent'd LVGL's own install rules
# (default "Unspecified" component) stay out of the .deb.
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT app)
install(FILES "${APP_GENERATED_DIR}/${PROJECT_NAME}.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/applications" COMPONENT app)

# Store/launcher icon. APPLaunch resolves the .desktop `Icon=` relative to
# /usr/share/APPLaunch/, and the store's web uploader reads the icon straight from
# the .deb (it parses the package, not app-builder.json). Install the 256x256 PNG
# as ${PROJECT_NAME}.png so `Icon=share/images/${PROJECT_NAME}.png` resolves both
# on-device and at upload time. Mirrors the CardputerZero/Template layout.
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/APPLaunch/share/images"
        RENAME "${PROJECT_NAME}.png" COMPONENT app)

# USB-gadget helper (root up/down of the configfs HID+ACM gadget). The app
# runs this on demand through sudo, with the device password typed in-app, so
# the package ships NO systemd service and installs NO sudoers file — nothing
# in it runs as root on its own, which keeps it store-eligible (the store CI
# rejects any bundled root *.service). It lands at the path the app looks for
# by default: /usr/lib/zero-cw-keyer/cw-usb-gadget.sh (override for an SSH
# dev run with CW_KEYER_GADGET=/path/to/scripts/cw-usb-gadget.sh).
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/cw-usb-gadget.sh"
        DESTINATION "lib/${PROJECT_NAME}" COMPONENT app)

set(CPACK_GENERATOR                "DEB")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_OUTPUT_FILE_PREFIX       "${CMAKE_CURRENT_SOURCE_DIR}/dist")
set(CPACK_PACKAGE_NAME             "${APP_DISPLAY_NAME}")
set(CPACK_PACKAGE_CONTACT          "${APP_MAINTAINER}")
set(CPACK_PACKAGE_VENDOR           "${APP_MAINTAINER}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${APP_PACKAGE_DESCRIPTION}")
set(CPACK_PACKAGE_VERSION          "${PROJECT_VERSION}")

set(CPACK_DEBIAN_PACKAGE_NAME         "zero-cw-keyer")
set(CPACK_DEBIAN_PACKAGE_VERSION      "${PROJECT_VERSION}")
set(CPACK_DEBIAN_PACKAGE_RELEASE      "${APP_DEBIAN_REVISION}")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${APP_DEBIAN_ARCHITECTURE}")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER   "${APP_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_SECTION      "hamradio")
set(CPACK_DEBIAN_PACKAGE_PRIORITY     "optional")
# fbdev LVGL app: links libc/libstdc++/libgcc + libgpiod v2 (runtime: libgpiod3).
set(CPACK_DEBIAN_PACKAGE_DEPENDS      "libc6, libstdc++6, libgcc-s1, libgpiod3, libasound2")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS    OFF)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)

set(CPACK_DEB_COMPONENT_INSTALL       ON)
set(CPACK_COMPONENTS_ALL              app)
set(CPACK_DEBIAN_APP_PACKAGE_NAME     "zero-cw-keyer")
set(CPACK_DEBIAN_APP_FILE_NAME        "DEB-DEFAULT")

include(CPack)
