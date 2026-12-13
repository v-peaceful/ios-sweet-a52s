/*
 * bm_menu.h — the boot manager's menu: model and renderer.
 *
 * The renderer writes into a plain 32-bit-per-pixel buffer so it can be
 * checked on the host (see host/host_test.c) and blitted to the panel by the
 * platform. The A52s panel is 1080x2400 and the bootloader leaves it mapped at
 * 0xE1000000, which is also the framebuffer XNU's AppleCLCD will use.
 */
#ifndef BM_MENU_H
#define BM_MENU_H

#include <stdint.h>

#include "bm_config.h"

#define BM_MENU_MAX_ROWS      (BM_MAX_ENTRIES + 6)

typedef struct {
	const BmConfig *cfg;
	int      selected;                 /* index into cfg->entries */
	int      countdown;                /* seconds left; < 0 = no countdown */
	int      rows;                     /* entry rows that fit on screen */
	char     status[BM_STATUS_MAX];    /* last line: what is happening */
	char     title[BM_NAME_MAX];
} BmMenu;

/* Colours, in the panel's a8r8g8b8 order (0xAARRGGBB). */
#define BM_COLOUR_BG      0xFF101820U
#define BM_COLOUR_PANEL   0xFF1C2A38U
#define BM_COLOUR_TITLE   0xFFFFC24BU
#define BM_COLOUR_TEXT    0xFFE8EEF4U
#define BM_COLOUR_DIM     0xFF8A97A6U
#define BM_COLOUR_SEL_BG  0xFF2E6FD6U
#define BM_COLOUR_SEL_TXT 0xFFFFFFFFU
#define BM_COLOUR_DEFAULT 0xFF57D9A3U

void bm_menu_init(BmMenu *m, const BmConfig *cfg, const char *title);

/* Handle one key. Returns 1 when the user confirmed an entry (the selected
 * index is then in m->selected), 0 otherwise. */
int bm_menu_key(BmMenu *m, int key);

/* The name of a key the platform delivered, for the panel and the log. */
const char *bm_menu_key_name(int key);

/*
 * Confirm without a confirm key. A phone that has only volume keys has no
 * key left to say "yes" with, so pressing the two of them together does it:
 * called with every up or down key and the time in milliseconds, this
 * answers BM_KEY_ENTER when the other of the two came within
 * BM_KEY_TOGETHER_MS, and the key itself otherwise.
 */
#define BM_KEY_TOGETHER_MS 400
int bm_menu_keys_together(int key, uint64_t now_ms);

/* Keys the platform layer delivers. */
#define BM_KEY_UP        0x1000
#define BM_KEY_DOWN      0x1001
#define BM_KEY_ENTER     0x1002
#define BM_KEY_ESC       0x1003
#define BM_KEY_POWER     0x1004
#define BM_KEY_VOL_UP    0x1005
#define BM_KEY_VOL_DOWN  0x1006

/* Render the menu into a pixel buffer. `px` holds width*height pixels of
 * 0xAARRGGBB; `stride` is the distance between rows in pixels. */
void bm_menu_render(const BmMenu *m, uint32_t *px, unsigned width,
		    unsigned height, unsigned stride);

/* Draw a string at (x, y) with the 8x16 font scaled by `scale`. */
void bm_draw_text(uint32_t *px, unsigned stride, unsigned width, unsigned height,
		  int x, int y, const char *s, uint32_t colour, int scale);

#endif /* BM_MENU_H */
