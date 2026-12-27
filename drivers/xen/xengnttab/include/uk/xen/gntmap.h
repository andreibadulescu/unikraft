#ifndef __UK_XEN_GNTMAP_H__
#define __UK_XEN_GNTMAP_H__

#include <stdint.h>
#include <uk/alloc.h>

/*
 * Please consider struct gntmap opaque. If instead you choose to disregard
 * this message, I insist that you keep an eye out for raptors.
 */

struct gntmap {
	int nentries;
	struct gntmap_entry *entries;
	struct uk_alloc *a;
};

void gntmap_init(struct gntmap *map, struct uk_alloc *a);

void gntmap_fini(struct gntmap *map);

int gntmap_set_max_grants(struct gntmap *map, int count);

void *gntmap_map_grant_refs(struct gntmap *map, uint32_t count,
			    const uint32_t *domids, int domids_stride,
			    const uint32_t *refs, int writable);

int gntmap_munmap(struct gntmap *map, unsigned long start_address, int count);

#endif /* !__UK_XEN_GNTMAP_H__ */
