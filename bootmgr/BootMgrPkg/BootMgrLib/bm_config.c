/*
 * bm_config.c — boot manager configuration model and INI parser.
 */
#include "bm_config.h"

#include "bm_format.h"
#include <stdlib.h>
#include <string.h>

static char *bm_trim(char *s)
{
	char *end;

	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
		s++;
	if (*s == 0)
		return s;
	end = s + strlen(s) - 1;
	while (end > s && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
		*end-- = 0;
	return s;
}

static void bm_copy(char *dst, size_t dstlen, const char *src)
{
	size_t n = strlen(src);

	if (n >= dstlen)
		n = dstlen - 1;
	memcpy(dst, src, n);
	dst[n] = 0;
}

const char *bm_type_name(BmEntryType type)
{
	switch (type) {
	case BM_TYPE_XNU_PAYLOAD:      return "xnu-payload";
	case BM_TYPE_ANDROID_BOOT_IMG: return "android-boot-img";
	case BM_TYPE_EFI_APP:          return "efi-app";
	default:                       return "none";
	}
}

BmEntryType bm_type_from_name(const char *name)
{
	if (!strcmp(name, "xnu-payload"))
		return BM_TYPE_XNU_PAYLOAD;
	if (!strcmp(name, "android-boot-img"))
		return BM_TYPE_ANDROID_BOOT_IMG;
	if (!strcmp(name, "efi-app"))
		return BM_TYPE_EFI_APP;
	return BM_TYPE_NONE;
}

/* One "key = value" line. Returns 0 on success, -1 on a malformed line. */
static int bm_apply_kv(char *key, char *value, BmEntry *entry, int is_entry,
		       BmConfig *cfg, char *err, size_t errlen)
{
	if (!strcmp(key, "name")) {
		if (is_entry)
			bm_copy(entry->name, sizeof(entry->name), value);
	} else if (!strcmp(key, "id")) {
		/* What bootmgr.conf's "default = ..." refers to. Without it
		 * the file name (without ".conf") is the id. */
		if (is_entry)
			bm_copy(entry->id, sizeof(entry->id), value);
	} else if (!strcmp(key, "type")) {
		if (is_entry) {
			entry->type = bm_type_from_name(value);
			if (entry->type == BM_TYPE_NONE) {
				bm_snprintf (err, errlen, "unknown type '%s'", value);
				return -1;
			}
		}
	} else if (!strcmp(key, "image")) {
		if (is_entry)
			bm_copy(entry->image, sizeof(entry->image), value);
	} else if (!strcmp(key, "cmdline")) {
		if (is_entry)
			bm_copy(entry->cmdline, sizeof(entry->cmdline), value);
	} else if (!strcmp(key, "args")) {
		if (is_entry)
			bm_copy(entry->args, sizeof(entry->args), value);
	} else if (!strcmp(key, "timeout")) {
		int t = atoi(value);
		if (is_entry)
			entry->timeout = t;
		else if (cfg)
			cfg->timeout = t;
	} else if (!strcmp(key, "default")) {
		if (is_entry) {
			entry->is_default = (!strcmp(value, "true") ||
					     !strcmp(value, "yes") ||
					     !strcmp(value, "1"));
		} else if (cfg) {
			bm_copy(cfg->default_name, sizeof(cfg->default_name), value);
		}
	} else if (!strcmp(key, "esp")) {
		if (!is_entry && cfg)
			bm_copy(cfg->esp_label, sizeof(cfg->esp_label), value);
	}
	/* Unknown keys are ignored on purpose: a newer configuration file must
	 * still load on an older manager. */
	return 0;
}

/*
 * Walk the text line by line. `entry` may be NULL for the global file, in
 * which case only the global keys are applied and `cfg` receives them.
 */
static int bm_scan(const char *text, size_t len, BmEntry *entry, int is_entry,
		    BmConfig *cfg, char *err, size_t errlen)
{
	char line[1024];
	size_t pos = 0;

	while (pos < len) {
		size_t start = pos;
		size_t n;
		char *p, *key, *value, *eq;

		while (pos < len && text[pos] != '\n')
			pos++;
		n = pos - start;
		if (pos < len)
			pos++;			/* consume the newline */
		if (n >= sizeof(line))
			n = sizeof(line) - 1;
		memcpy(line, text + start, n);
		line[n] = 0;

		p = bm_trim(line);
		if (*p == 0 || *p == '#' || *p == ';')
			continue;

		eq = strchr(p, '=');
		if (!eq) {
			if (err && errlen)
				bm_snprintf (err, errlen, "expected 'key = value'");
			return -1;
		}
		*eq = 0;
		key = bm_trim(p);
		value = bm_trim(eq + 1);
		if (*key == 0) {
			if (err && errlen)
				bm_snprintf (err, errlen, "empty key");
			return -1;
		}
		if (bm_apply_kv(key, value, entry, is_entry, cfg, err, errlen))
			return -1;
	}
	return 0;
}

int bm_config_parse_text(const char *text, size_t len, BmEntry *entry,
			  int is_entry, char *err, size_t errlen)
{
	if (err && errlen)
		err[0] = 0;
	if (!entry)
		return -1;

	entry->type = BM_TYPE_NONE;
	entry->timeout = -1;
	entry->is_default = 0;
	entry->id[0] = entry->name[0] = entry->image[0] = entry->cmdline[0] =
		entry->args[0] = 0;

	return bm_scan(text, len, entry, is_entry, NULL, err, errlen);
}

int bm_config_parse_global(const char *text, size_t len, BmConfig *cfg,
			    char *err, size_t errlen)
{
	BmEntry scratch;

	if (!cfg)
		return -1;
	if (err && errlen)
		err[0] = 0;

	memset(&scratch, 0, sizeof(scratch));
	scratch.timeout = -1;
	return bm_scan(text, len, &scratch, 0, cfg, err, errlen);
}

int bm_config_is_conf(const char *name, size_t len)
{
	static const char want[] = ".conf";
	size_t i;

	if (len < 6)
		return 0;
	/* An 8.3 short name ("ANDROI~1.CON") differs in case from the long
	 * one, and so may the file the user typed. */
	for (i = 0; i < 5; i++) {
		char a = name[len - 5 + i];

		if (a >= 'A' && a <= 'Z')
			a = (char)(a + 0x20);
		if (a != want[i])
			return 0;
	}
	return 1;
}

static int bm_ieq(const char *a, const char *b)
{
	while (*a && *b) {
		char x = *a, y = *b;

		if (x >= 'A' && x <= 'Z')
			x = (char)(x + 0x20);
		if (y >= 'A' && y <= 'Z')
			y = (char)(y + 0x20);
		if (x != y)
			return 0;
		a++;
		b++;
	}
	return *a == 0 && *b == 0;
}

/* The file name without its extension: "android.conf" -> "android". */
static void bm_stem(char *dst, size_t dstlen, const char *file)
{
	size_t n = 0;

	while (file[n] && file[n] != '.' && n < dstlen - 1) {
		dst[n] = file[n];
		n++;
	}
	dst[n] = 0;
}

int bm_config_load_entries(BmConfig *cfg, const char *dir,
			   char names[][BM_NAME_MAX], size_t count,
			   bm_config_read_fn read, void *ctx,
			   char *why, size_t whylen)
{
	char path[BM_PATH_MAX];
	char text[BM_CONF_MAX];
	char err[128];
	int added = 0, failed = 0, found = 0;
	const char *last = NULL;
	const char *lasterr = NULL;

	if (why && whylen)
		why[0] = 0;
	for (size_t i = 0; i < count && cfg->count < BM_MAX_ENTRIES; i++) {
		BmEntry entry;
		size_t len = strlen(names[i]);
		size_t got;

		/* Only .conf files are entries; ".", ".." and anything else
		 * in the listing are not. */
		if (!bm_config_is_conf(names[i], len))
			continue;
		found++;

		/* The platform path is built here, in portable code, because
		 * this is exactly the line that was wrong on the phone: a
		 * formatting mistake in the UEFI layer turned every entry
		 * path into garbage and each file open failed in silence. */
		bm_snprintf (path, sizeof(path), "%s/%s", dir, names[i]);
		got = read(ctx, path, text, sizeof(text) - 1);
		if (got == (size_t)-1) {
			failed++;
			last = names[i];
			lasterr = "cannot read";
			continue;
		}
		text[got] = 0;

		memset(&entry, 0, sizeof(entry));
		if (bm_config_parse_text(text, got, &entry, 1, err,
					 sizeof(err)) != 0) {
			failed++;
			last = names[i];
			lasterr = err;
			continue;
		}
		/* Without a type the menu could only answer "unknown entry
		 * type" when it is picked. */
		if (entry.type == BM_TYPE_NONE) {
			failed++;
			last = names[i];
			lasterr = "no type";
			continue;
		}
		if (!entry.id[0])
			bm_stem(entry.id, sizeof(entry.id), names[i]);
		/* A file name without its extension makes a better label than
		 * nothing, but the entry's own name wins. */
		if (!entry.name[0])
			bm_stem(entry.name, sizeof(entry.name), names[i]);

		cfg->entries[cfg->count++] = entry;
		added++;
	}

	if (added == 0 && why && whylen) {
		if (failed)
			bm_snprintf (why, whylen, "%s/%s: %s", dir, last, lasterr);
		else if (found)
			bm_snprintf (why, whylen, "%s: no entry fits", dir);
		else
			bm_snprintf (why, whylen, "%s: no .conf files", dir);
	}
	return added;
}

int bm_config_default_index(const BmConfig *cfg)
{
	int i;

	if (!cfg)
		return -1;
	if (cfg->default_name[0]) {
		/* "default = none": never boot anything by itself. */
		if (bm_ieq(cfg->default_name, "none"))
			return -1;
		/* By id first ("android"), then by the name shown in the
		 * menu ("Android (stock)"). Both ignore case. Matching the
		 * name only, and case-sensitively, meant "default = android"
		 * matched nothing at all and the countdown picked whichever
		 * entry carried "default = true". */
		for (i = 0; i < cfg->count; i++)
			if (cfg->entries[i].id[0] &&
			    bm_ieq(cfg->entries[i].id, cfg->default_name))
				return i;
		for (i = 0; i < cfg->count; i++)
			if (bm_ieq(cfg->entries[i].name, cfg->default_name))
				return i;
	}
	for (i = 0; i < cfg->count; i++)
		if (cfg->entries[i].is_default)
			return i;
	return -1;
}

void bm_config_finalise(BmConfig *cfg)
{
	int i, def;

	if (!cfg)
		return;
	if (cfg->timeout < 0)
		cfg->timeout = 0;
	for (i = 0; i < cfg->count; i++)
		if (cfg->entries[i].timeout < 0)
			cfg->entries[i].timeout = cfg->timeout;

	/* A named default overrides the per-entry flag; make the flags agree so
	 * the menu can show which entry is the default. */
	def = bm_config_default_index(cfg);
	for (i = 0; i < cfg->count; i++)
		cfg->entries[i].is_default = (i == def);
}
