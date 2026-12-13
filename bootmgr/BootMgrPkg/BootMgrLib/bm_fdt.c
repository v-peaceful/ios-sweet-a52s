/*
 * bm_fdt.c — in-place editing of a flattened device tree.
 *
 * The flattened device tree format:
 *
 *   header: magic, totalsize, off_dt_struct, off_dt_strings, off_mem_rsvmap,
 *           version, last_comp_version, boot_cpuid_phys, size_dt_strings,
 *           size_dt_struct
 *   struct block: tokens, big-endian
 *           1 = BEGIN_NODE, 2 = END_NODE, 3 = PROP, 4 = NOP, 9 = END
 *           PROP: length, nameoff, then the value, padded to four bytes
 *   strings block: NUL separated names, indexed by nameoff
 */
#include "bm_fdt.h"

#include <string.h>

#define FDT_BEGIN_NODE 1
#define FDT_END_NODE   2
#define FDT_PROP       3
#define FDT_NOP        4
#define FDT_END        9

static uint32_t be32 (const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static void put_be64 (uint8_t *p, uint64_t value)
{
	p[0] = (uint8_t)(value >> 56);
	p[1] = (uint8_t)(value >> 48);
	p[2] = (uint8_t)(value >> 40);
	p[3] = (uint8_t)(value >> 32);
	p[4] = (uint8_t)(value >> 24);
	p[5] = (uint8_t)(value >> 16);
	p[6] = (uint8_t)(value >> 8);
	p[7] = (uint8_t)value;
}

long
bm_fdt_find (
  const void *fdt,
  size_t     len,
  const char *path,
  const char *prop,
  unsigned  *size
  )
{
	const uint8_t *buf = fdt;
	uint32_t off_struct, off_strings, size_struct, size_strings;
	uint32_t pos, depth = 0;
	char     current[256];		/* the path of the node being walked */
	const char *want = path;
	size_t   want_len;

	if (size != NULL)
		*size = 0;
	if (len < 40 || be32 (buf) != BM_FDT_MAGIC)
		return -1;

	off_struct  = be32 (buf + 8);
	off_strings = be32 (buf + 12);
	size_struct = be32 (buf + 36);
	size_strings = be32 (buf + 32);
	if (off_struct + size_struct > len || off_strings + size_strings > len)
		return -1;

	want_len = strlen (want);
	if (want_len < 2 || want[0] != '/')
		return -1;

	current[0] = 0;

	pos = off_struct;
	while (pos + 4 <= off_struct + size_struct) {
		uint32_t token = be32 (buf + pos);

		pos += 4;
		if (token == FDT_NOP)
			continue;

		if (token == FDT_BEGIN_NODE) {
			uint32_t name = pos;
			uint32_t namelen;
			size_t   used;

			while (pos < off_struct + size_struct && buf[pos] != 0)
				pos++;
			namelen = pos - name;
			pos = (pos + 4) & ~3U;
			depth++;

			/* Build the path of this node: the parent's path, a
			 * slash and the node's own name. The root has an
			 * empty name, so its path stays empty and its
			 * children start with the slash. */
			used = strlen (current);
			if (used == 0) {
				if (namelen == 0) {
					current[0] = 0;	/* the root */
				} else {
					if (1 + namelen + 1 > sizeof (current)) {
						return -1;
					}
					current[0] = '/';
					memcpy (current + 1, buf + name, namelen);
					current[1 + namelen] = 0;
				}
			} else {
				if (used + 1 + namelen + 1 > sizeof (current)) {
					return -1;
				}
				current[used] = '/';
				memcpy (current + used + 1, buf + name, namelen);
				current[used + 1 + namelen] = 0;
			}
			continue;
		}

		if (token == FDT_END_NODE) {
			size_t used;

			if (depth == 0)
				return -1;
			depth--;
			used = strlen (current);
			/* Remove the last component: the path up to its slash. */
			while (used > 0 && current[used - 1] != '/')
				used--;
			if (used > 0)
				used--;
			current[used] = 0;
			continue;
		}

		if (token != FDT_PROP)
			break;

		{
			uint32_t vlen = be32 (buf + pos);
			uint32_t nameoff = be32 (buf + pos + 4);
			const char *name;

			pos += 8;
			if (nameoff >= size_strings)
				return -1;
			name = (const char *)buf + off_strings + nameoff;

			/* A property belongs to the node whose path is the one
			 * being walked. */
			if (strcmp (current, want) == 0 && strcmp (name, prop) == 0) {
				if (size != NULL)
					*size = vlen;
				return (long)pos;
			}
			pos += (vlen + 3) & ~3U;
		}
	}
	return -1;
}

int
bm_fdt_set_u64 (
  void       *fdt,
  size_t      len,
  const char *path,
  const char *prop,
  uint64_t    value
  )
{
	long     off;
	unsigned size = 0;

	off = bm_fdt_find (fdt, len, path, prop, &size);
	if (off < 0)
		return -1;
	if (size != 8)
		return -1;		/* not a 64-bit cell; not patchable in place */
	put_be64 ((uint8_t *)fdt + off, value);
	return 0;
}

int
bm_fdt_set_string (
  void       *fdt,
  size_t      len,
  const char *path,
  const char *prop,
  const char *value
  )
{
	long     off;
	unsigned size = 0;
	size_t   n = strlen (value) + 1;

	off = bm_fdt_find (fdt, len, path, prop, &size);
	if (off < 0)
		return -1;
	if (size < n)
		return -1;		/* would have to grow the property */
	memcpy ((uint8_t *)fdt + off, value, n);
	memset ((uint8_t *)fdt + off + n, 0, size - n);
	return 0;
}
