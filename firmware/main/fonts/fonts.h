#pragma once
/* 自动生成：firmware/tools/gen_fonts.py；请勿手工编辑。 */
/* 板端 UI 专用中文字库：仅含界面实际用到的字符（ASCII + 中文符号）。 */
#include <stdbool.h>
#include <stdint.h>
#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ui_font_9r：提示/标签，471 个字形 */
extern const gfx_font_t ui_font_9r;
/* ui_font_10r：正文/值，471 个字形 */
extern const gfx_font_t ui_font_10r;
/* ui_font_11b：列表项/按钮，471 个字形 */
extern const gfx_font_t ui_font_11b;
/* ui_font_12b：页头/标题，471 个字形 */
extern const gfx_font_t ui_font_12b;

/* 字库是否包含某码点（按码点升序二分查找）。 */
bool ui_font_has_glyph(const gfx_font_t *font, uint32_t cp);

#ifdef __cplusplus
}
#endif
