# cardputer-cw-keyer — slim LVGL v9.5 CW keyer UI for the CardputerZero LCD.
#
#   desktop preview (SDL):  cmake -S . -B build-desktop -DUSE_DESKTOP=ON  && cmake --build build-desktop
#   device (fbdev):         cmake -S . -B build-dev     -DUSE_DESKTOP=OFF && cmake --build build-dev -j1
#
# LVGL is pulled in with FetchContent and configured by src/lv_conf.h
# (via LV_CONF_INCLUDE_SIMPLE). The device build reads the key with libgpiod v2
# (apt: libgpiod-dev). See README.md.
cmake_minimum_required(VERSION 3.16)
project(cardputer-cw-keyer VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(USE_DESKTOP "Build the desktop SDL preview (OFF = device fbdev build)" ON)

include(FetchContent)

# Keep LVGL lean: no bundled examples/demos, and no ThorVG (we draw no vector
# graphics — building ThorVG is heavy for the RAM-starved Pi).
set(CONFIG_LV_BUILD_EXAMPLES       OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS          OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL  OFF CACHE BOOL "" FORCE)

set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/lv_conf.h" CACHE PATH "" FORCE)

FetchContent_Declare(
    lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG        v9.5.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(lvgl)

# USE_DESKTOP must reach lv_conf.h (compiled into every LVGL unit) and our
# sources. Defining it PUBLIC on lvgl propagates to the executable.
if(USE_DESKTOP)
    target_compile_definitions(lvgl PUBLIC USE_DESKTOP=1)
    find_package(SDL2 REQUIRED)
    if(TARGET SDL2::SDL2)
        target_link_libraries(lvgl PUBLIC SDL2::SDL2)
    else()
        target_include_directories(lvgl PUBLIC ${SDL2_INCLUDE_DIRS})
        target_link_libraries(lvgl PUBLIC ${SDL2_LIBRARIES})
    endif()
else()
    target_compile_definitions(lvgl PUBLIC USE_DESKTOP=0)
endif()

add_executable(cardputer-cw-keyer
    src/main.cpp
    src/cw/cw_keyer.cpp
    src/platform/cw_input.cpp
    src/platform/sidetone.cpp
    src/platform/usb_hid.cpp
    src/platform/usb_output.cpp
    src/platform/usb_gadget.cpp
    src/winkeyer/winkeyer.cpp
)
target_include_directories(cardputer-cw-keyer PRIVATE
    ${lvgl_SOURCE_DIR}                               # "lvgl.h" and "src/drivers/..."
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cw
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${CMAKE_CURRENT_SOURCE_DIR}/src/winkeyer
)

# CwInput runs a worker thread in both builds.
find_package(Threads REQUIRED)
target_link_libraries(cardputer-cw-keyer PRIVATE lvgl Threads::Threads)

if(NOT USE_DESKTOP)
    # Device build: link libm and libgpiod v2 (the key is read on GPIO lines).
    find_library(GPIOD_LIBRARY NAMES gpiod REQUIRED)
    find_path(GPIOD_INCLUDE_DIR NAMES gpiod.h REQUIRED)
    target_include_directories(cardputer-cw-keyer PRIVATE ${GPIOD_INCLUDE_DIR})
    target_link_libraries(cardputer-cw-keyer PRIVATE ${GPIOD_LIBRARY} m)

    # Sidetone audio via ALSA (apt: libasound2-dev). Routes through PipeWire's
    # ALSA shim on Trixie when "default" is opened.
    find_library(ASOUND_LIBRARY NAMES asound REQUIRED)
    find_path(ALSA_INCLUDE_DIR NAMES alsa/asoundlib.h REQUIRED)
    target_include_directories(cardputer-cw-keyer PRIVATE ${ALSA_INCLUDE_DIR})
    target_link_libraries(cardputer-cw-keyer PRIVATE ${ASOUND_LIBRARY})

    # .deb packaging (CPack DEB) + APPLaunch .desktop — device build only.
    include(cmake/cm0-package.cmake)
endif()
