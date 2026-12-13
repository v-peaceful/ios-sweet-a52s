/*
 * bm_menu.c — the boot manager's menu: model and renderer.
 */
#include "bm_menu.h"

#include "bm_format.h"
#include <string.h>

#include "bm_font.h"

#define BM_MARGIN       48
#define BM_TITLE_H      140
#define BM_ENTRY_H      96
#define BM_SCALE        3		/* the 8x16 font is scaled up for a phone */
#define BM_GLYPH_W      (8 * BM_SCALE)
#define BM_GLYPH_H      (16 * BM_SCALE)

void bm_menu_init(BmMenu *m, const BmConfig *cfg, const char *title)
{
	memset(m, 0, sizeof(*m));
	m->cfg = cfg;
	m->selected = 0;
	m->countdown = cfg ? cfg->timeout : 0;
	m->rows = BM_MENU_MAX_ROWS;
	m->status[0] = 0;
	bm_snprintf (m->title, sizeof(m->title), "%s", title ? title : "Boot manager");
}

int bm_menu_key(BmMenu *m, int key)
{
	int count = (m->cfg && m->cfg->count) ? m->cfg->count : 0;

	switch (key) {
	case BM_KEY_UP:
		if (count) {
			m->selected = (m->selected - 1 + count) % count;
			m->countdown = -1;	/* the user took over */
		}
		break;
	case BM_KEY_DOWN:
		if (count) {
			m->selected = (m->selected + 1) % count;
			m->countdown = -1;
		}
		break;
	case BM_KEY_ENTER:
		return 1;
	case BM_KEY_ESC:
		return 1;
	case BM_KEY_POWER:
	case BM_KEY_VOL_UP:
	case BM_KEY_VOL_DOWN:
		m->countdown = -1;
		break;
	default:
		break;
	}
	return 0;
}

const char *bm_menu_key_name(int key)
{
	switch (key) {
	case BM_KEY_UP:       return "up";
	case BM_KEY_DOWN:     return "down";
	case BM_KEY_ENTER:    return "confirm";
	case BM_KEY_ESC:      return "confirm (esc)";
	case BM_KEY_POWER:    return "power";
	case BM_KEY_VOL_UP:   return "volume up";
	case BM_KEY_VOL_DOWN: return "volume down";
	default:              return "no function";
	}
}

int bm_menu_keys_together(int key, uint64_t now_ms)
{
	static int      last = 0;
	static uint64_t last_ms = 0;

	if (key != BM_KEY_UP && key != BM_KEY_DOWN) {
		return key;
	}
	/* The same key twice in a row is the user scrolling: never a
	 * confirmation. Only the other key, right after it, is. */
	if (last != 0 && last != key && now_ms - last_ms <= BM_KEY_TOGETHER_MS) {
		last = 0;
		return BM_KEY_ENTER;
	}
	last = key;
	last_ms = now_ms;
	return key;
}

void bm_draw_text(uint32_t *px, unsigned stride, unsigned width, unsigned height,
		  int x, int y, const char *s, uint32_t colour, int scale)
{
	if (scale < 1)
		scale = 1;
	for (const char *c = s; *c; c++) {
		unsigned char ch = (unsigned char)*c;
		const unsigned char *glyph;

		if (ch < 0x20 || ch > 0x7e)
			ch = '?';
		glyph = bm_font8x16[ch - 0x20];

		for (int gy = 0; gy < 16; gy++) {
			for (int gx = 0; gx < 8; gx++) {
				if (!(glyph[gy] & (0x80 >> gx)))
					continue;
				for (int sy = 0; sy < scale; sy++) {
					int py = y + gy * scale + sy;
					if (py < 0 || py >= (int)height)
						continue;
					for (int sx = 0; sx < scale; sx++) {
						int pxx = x + gx * scale + sx;
						if (pxx < 0 || pxx >= (int)width)
							continue;
						px[(unsigned)py * stride + (unsigned)pxx] = colour;
					}
				}
			}
		}
		x += BM_GLYPH_W;
	}
}

static void bm_fill_rect(uint32_t *px, unsigned stride, unsigned width,
			 unsigned height, int x, int y, int w, int h, uint32_t colour)
{
	for (int j = 0; j < h; j++) {
		int py = y + j;
		if (py < 0 || py >= (int)height)
			continue;
		for (int i = 0; i < w; i++) {
			int pxx = x + i;
			if (pxx < 0 || pxx >= (int)width)
				continue;
			px[(unsigned)py * stride + (unsigned)pxx] = colour;
		}
	}
}

void bm_menu_render(const BmMenu *m, uint32_t *px, unsigned width,
		    unsigned height, unsigned stride)
{
	const BmConfig *cfg = m->cfg;
	char line[128];
	int y;

	bm_fill_rect(px, stride, width, height, 0, 0, (int)width, (int)height,
		     BM_COLOUR_BG);

	/* Title bar. */
	bm_fill_rect(px, stride, width, height, 0, 0, (int)width, BM_TITLE_H,
		     BM_COLOUR_PANEL);
	bm_draw_text(px, stride, width, height, BM_MARGIN, 40, m->title,
		     BM_COLOUR_TITLE, BM_SCALE);

	/* Entries. */
	y = BM_TITLE_H + 40;
	for (int i = 0; i < cfg->count; i++) {
		const BmEntry *e = &cfg->entries[i];
		int selected = (i == m->selected);
		uint32_t bg = selected ? BM_COLOUR_SEL_BG : BM_COLOUR_BG;
		uint32_t fg = selected ? BM_COLOUR_SEL_TXT : BM_COLOUR_TEXT;

		bm_fill_rect(px, stride, width, height, BM_MARGIN - 16, y - 12,
			     (int)width - 2 * (BM_MARGIN - 16), BM_ENTRY_H, bg);
		bm_draw_text(px, stride, width, height, BM_MARGIN, y, e->name, fg,
			     BM_SCALE);

		/* On the right: the type, and a marker on the default entry. */
		bm_snprintf (line, sizeof(line), "%s%s", bm_type_name(e->type),
			 e->is_default ? "  *" : "");
		{
			int tw = (int)strlen(line) * BM_GLYPH_W;
			bm_draw_text(px, stride, width, height,
				     (int)width - BM_MARGIN - tw, y, line,
				     selected ? BM_COLOUR_SEL_TXT : BM_COLOUR_DIM,
				     BM_SCALE);
		}
		y += BM_ENTRY_H + 12;
	}

	/* Footer: the countdown, two lines of help and the status line. Each
	 * line gets its own row: at this scale only 45 characters fit across
	 * 1080 pixels. */
	y = (int)height - 310;
	bm_fill_rect(px, stride, width, height, 0, y - 30, (int)width, 290,
		     BM_COLOUR_PANEL);
	if (m->countdown >= 0)
		bm_snprintf (line, sizeof(line), "Booting in %d s", m->countdown);
	else
		bm_snprintf (line, sizeof(line), "Ready");
	bm_draw_text(px, stride, width, height, BM_MARGIN, y, line, BM_COLOUR_TITLE,
		     BM_SCALE);

	bm_snprintf (line, sizeof(line), "up/down to choose");
	bm_draw_text(px, stride, width, height, BM_MARGIN, y + 62, line,
		     BM_COLOUR_DIM, BM_SCALE);

	bm_snprintf (line, sizeof(line), "enter, or up+down together, to boot");
	bm_draw_text(px, stride, width, height, BM_MARGIN, y + 124, line,
		     BM_COLOUR_DIM, BM_SCALE);

	if (m->status[0])
		bm_draw_text(px, stride, width, height, BM_MARGIN, y + 186, m->status,
			     BM_COLOUR_TEXT, BM_SCALE);
}
