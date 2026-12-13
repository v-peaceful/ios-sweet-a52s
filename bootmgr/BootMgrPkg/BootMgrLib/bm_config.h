/*
 * bm_config.h — boot manager configuration model and INI parser.
 *
 * The configuration lives on the boot manager's FAT volume (the ESP):
 *
 *   ESP:/bootmgr/bootmgr.conf          global settings
 *   ESP:/bootmgr/entries/<name>.conf   one file per boot entry
 *
 * The format is deliberately boring: "key = value" lines, "#" or ";" comments,
 * blank lines ignored. Unknown keys are ignored so an old manager can read a
 * newer configuration.
 */
#ifndef BM_CONFIG_H
#define BM_CONFIG_H

#include <stddef.h>

#define BM_MAX_ENTRIES      16
#define BM_NAME_MAX         64
#define BM_PATH_MAX         256
#define BM_CMDLINE_MAX      608   /* XNU's boot_args CommandLine is 608 bytes */
#define BM_ARGS_MAX         256
#define BM_STATUS_MAX       160
#define BM_CONF_MAX         4096  /* the most that is read of one configuration file */

/* What a boot entry does when it is selected. */
typedef enum {
	BM_TYPE_NONE = 0,
	BM_TYPE_XNU_PAYLOAD,     /* an ios-sweet SWEETXNU payload: boot XNU */
	BM_TYPE_ANDROID_BOOT_IMG,/* a stock Android boot image: boot Android */
	BM_TYPE_EFI_APP          /* any .efi on the ESP: chain-load it */
} BmEntryType;

typedef struct {
	char        id[BM_NAME_MAX];      /* the `id` key, else the file name without ".conf" */
	char        name[BM_NAME_MAX];
	BmEntryType type;
	char        image[BM_PATH_MAX];   /* path on the ESP, relative to its root */
	char        cmdline[BM_CMDLINE_MAX];
	char        args[BM_ARGS_MAX];    /* for BM_TYPE_EFI_APP */
	int         timeout;              /* seconds; < 0 = inherit the global one */
	int         is_default;
} BmEntry;

typedef struct {
	BmEntry entries[BM_MAX_ENTRIES];
	int     count;
	char    default_name[BM_NAME_MAX];/* empty: the first default entry wins */
	int     timeout;                  /* seconds before the default is booted */
	char    esp_label[BM_NAME_MAX];   /* which volume the configuration came from */
} BmConfig;

/* Parse one "key = value" configuration file. Returns 0 on success.
 * `is_entry` selects the entry schema (unknown keys are ignored either way). */
int bm_config_parse_text(const char *text, size_t len, BmEntry *entry,
			  int is_entry, char *err, size_t errlen);

/* Parse a global configuration file (bootmgr.conf). */
int bm_config_parse_global(const char *text, size_t len, BmConfig *cfg,
			    char *err, size_t errlen);

/*
 * Read one configuration file into a buffer. Returns the number of bytes
 * read (at most `len`), or (size_t)-1 when the file cannot be read. This is
 * the only thing the entry loader needs from the platform, so the whole
 * loader runs in the host test with a reader that reads from disk.
 */
typedef size_t (*bm_config_read_fn)(void *ctx, const char *path, char *buf,
				    size_t len);

/*
 * Load every "<name>.conf" in `names` (the listing of directory `dir`) as a
 * boot entry and append it to `cfg`. Files that cannot be read or parsed are
 * skipped, and when nothing could be loaded `why` says which file and why.
 * Returns the number of entries added.
 */
int bm_config_load_entries(BmConfig *cfg, const char *dir,
			   char names[][BM_NAME_MAX], size_t count,
			   bm_config_read_fn read, void *ctx,
			   char *why, size_t whylen);

/* Does this file name end in ".conf", ignoring case? */
int bm_config_is_conf(const char *name, size_t len);

/* Fill in the derived fields: which entry is the default, and the effective
 * per-entry timeout. Call after every entry has been added. */
void bm_config_finalise(BmConfig *cfg);

/* Index of the default entry, or -1. */
int bm_config_default_index(const BmConfig *cfg);

/* Human-readable name of an entry type, for the menu and the log. */
const char *bm_type_name(BmEntryType type);

/* Parse a type name ("xnu-payload", "android-boot-img", "efi-app"). */
BmEntryType bm_type_from_name(const char *name);

#endif /* BM_CONFIG_H */
