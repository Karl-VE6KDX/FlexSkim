// SPDX-License-Identifier: GPL-3.0-or-later
/// @file web_assets.h
/// @brief The web GUI page, compiled into the program from web/index.html (see cmake/embed.cmake).
#ifndef FLEXSKIM_WEB_ASSETS_H
#define FLEXSKIM_WEB_ASSETS_H

#include <stddef.h>

extern const unsigned char web_index_html[];
extern const size_t web_index_html_len;
extern const unsigned char web_help_html[];
extern const size_t web_help_html_len;
extern const unsigned char web_touch_icon_png[];
extern const size_t web_touch_icon_png_len;

#endif // FLEXSKIM_WEB_ASSETS_H
