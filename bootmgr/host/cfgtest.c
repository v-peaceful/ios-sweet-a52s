#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bm_config.h"

static char *slurp(const char *p, size_t *n) {
	FILE *f = fopen(p, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
	char *b = malloc(l + 1);
	fread(b, 1, l, f); b[l] = 0; fclose(f);
	*n = l; return b;
}

int main(void) {
	BmConfig cfg; char err[160];
	memset(&cfg, 0, sizeof cfg);
	size_t n; char *d = slurp("../esp/bootmgr.conf", &n);
	if (!d) { printf("cannot read bootmgr.conf\n"); return 1; }
	bm_config_parse_global(d, n, &cfg, err, sizeof err);
	printf("global: default='%s' timeout=%d err='%s'\n", cfg.default_name, cfg.timeout, err);
	free(d);

	const char *ents[] = { "../esp/entries/ios.conf", "../esp/entries/android.conf" };
	for (int i = 0; i < 2; i++) {
		BmEntry e; memset(&e, 0, sizeof e);
		d = slurp(ents[i], &n);
		if (!d) { printf("%s: MISSING\n", ents[i]); continue; }
		int rc = bm_config_parse_text(d, n, &e, 1, err, sizeof err);
		printf("%s: rc=%d name='%s' type=%d image='%s' err='%s'\n",
		       ents[i], rc, e.name, e.type, e.image, err);
		free(d);
	}
	return 0;
}
