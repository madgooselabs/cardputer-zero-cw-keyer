/*
 * Minimal LVGL v9.5 configuration for this app.
 *
 * This is a PARTIAL config: only the options we care about are set here.
 * Everything else falls back to LVGL's built-in defaults, because
 * lv_conf_internal.h guards every option with #ifndef. Pulled in via
 * LV_CONF_INCLUDE_SIMPLE (see CMakeLists.txt).
 *
 * Chosen for the CardputerZero's tested setup:
 *   - 16bpp RGB565 framebuffer on device (/dev/fb0); 32bpp on the SDL preview
 *   - Linux fbdev on device, SDL window on the desktop preview
 *   - built-in Montserrat fonts (no FreeType dependency)
 */
#if 1 /* Set to "1" to enable this content. */
#ifndef LV_CONF_H
#define LV_CONF_H

/* lv_conf.h is also pulled into LVGL's SIMD .S files via lv_conf_internal.h,
 * where the assembler preprocesses it. Keep C headers out of the assembler's
 * way (glibc <stdint.h> emits typedefs that GAS can't parse). */
#ifndef __ASSEMBLER__
#include <stdint.h>
#endif

/* Color depth must match the render target. The CardputerZero's /dev/fb0 is
 * 16bpp RGB565 (confirmed via fbset: rgba 5/11,6/5,5/0), so the device build
 * renders at 16bpp — no driver conversion. The SDL desktop preview uses 32bpp. */
#if defined(USE_DESKTOP) && USE_DESKTOP
#  define LV_COLOR_DEPTH 32
#else
#  define LV_COLOR_DEPTH 16
#endif

/* Single-threaded: a file-tail lv_timer feeds the UI on the LVGL thread,
 * so we need no RTOS/threading integration. */
#define LV_USE_OS LV_OS_NONE

/* Small built-in heap — this app has only a handful of objects. */
#define LV_USE_STDLIB_MALLOC LV_STDLIB_BUILTIN
#define LV_MEM_SIZE (1024U * 1024U)

/* Display backend: SDL window on the desktop, Linux fbdev on the device. */
#if defined(USE_DESKTOP) && USE_DESKTOP
#  define LV_USE_SDL 1
#else
#  define LV_USE_LINUX_FBDEV 1
#  define LV_LINUX_FBDEV_RENDER_MODE LV_DISPLAY_RENDER_MODE_PARTIAL
#  define LV_LINUX_FBDEV_BUFFER_COUNT 0
#  define LV_LINUX_FBDEV_BUFFER_SIZE 60
#  define LV_LINUX_FBDEV_MMAP 1
#endif

/* Built-in fonts. */
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14

/* Light logging to stdout. */
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/* We draw only labels/panels — no vector graphics. Turning ThorVG off keeps
 * the native build light enough for the RAM-starved Pi. */
#define LV_USE_VECTOR_GRAPHIC 0
#define LV_USE_THORVG_INTERNAL 0
#define LV_USE_THORVG_EXTERNAL 0

#endif /* LV_CONF_H */
#endif /* content enable */
