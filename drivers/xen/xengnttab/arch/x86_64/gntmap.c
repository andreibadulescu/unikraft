/*
 * Manages grant mappings from other domains.
 *
 * Diego Ongaro <diego.ongaro@citrix.com>, July 2008
 *
 * Files of libxengnttab contain a gntmap, which is an array of
 * (host address, grant handle) pairs. Grant handles come from a hypervisor map
 * operation and are needed for the corresponding unmap.
 *
 * This is a rather naive implementation in terms of performance. If we start
 * using it frequently, there's definitely some low-hanging fruit here.
 *
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to
 * deal in the Software without restriction, including without limitation the
 * rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
 * sell copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#include <errno.h>
#include <uk/print.h>
#include <uk/xen/gntmap.h>
#include <xen/grant_table.h>
#include <xen-x86/mm.h>
#include <xen-x86/hypercall.h>

#define DEFAULT_MAX_GRANTS 128

struct gntmap_entry {
	unsigned long host_addr;
	grant_handle_t handle;
};

static inline int gntmap_entry_used(struct gntmap *map, int idx)
{
	return map->entries[idx].host_addr != 0;
}

static int gntmap_find_free_entry(struct gntmap *map)
{
	int i;

	for (i = 0; i < map->nentries; i++) {
		if (!gntmap_entry_used(map, i))
			return i;
	}

	uk_pr_debug("gntmap %p: all %d entries full\n", map, map->nentries);
	return -1;
}

static int gntmap_find_entry(struct gntmap *map, unsigned long addr)
{
	int i;

	for (i = 0; i < map->nentries; i++) {
		if (map->entries[i].host_addr == addr)
			return i;
	}
	return -1;
}

int gntmap_set_max_grants(struct gntmap *map, int count)
{
	if (map->nentries != 0)
		return -EBUSY;

	map->entries = uk_calloc(map->a, count, sizeof(*map->entries));
	if (!map->entries)
		return -ENOMEM;

	map->nentries = count;
	return 0;
}

static int gntmap_unmap_grant_ref(struct gntmap *map, int idx)
{
	struct gntmap_entry *entry = &map->entries[idx];
	struct gnttab_unmap_grant_ref op;
	int rc;

	op.host_addr = entry->host_addr;
	op.dev_bus_addr = 0;
	op.handle = entry->handle;

	rc = HYPERVISOR_grant_table_op(GNTTABOP_unmap_grant_ref, &op, 1);
	if (rc != 0 || op.status != GNTST_okay) {
		uk_pr_err("GNTTABOP_unmap_grant_ref failed: rc=%d status=%d\n",
			  rc, op.status);
		return rc != 0 ? rc : op.status;
	}

	/* Xen clears the PTE, which returns the page to the demand area */
	entry->host_addr = 0;
	return 0;
}

static int gntmap_map_grant_ref(struct gntmap *map, int idx,
				unsigned long host_addr, uint32_t domid,
				uint32_t ref, int writable)
{
	struct gntmap_entry *entry = &map->entries[idx];
	struct gnttab_map_grant_ref op;
	int rc;

	op.ref = (grant_ref_t)ref;
	op.dom = (domid_t)domid;
	op.host_addr = host_addr;
	op.flags = GNTMAP_host_map;
	if (!writable)
		op.flags |= GNTMAP_readonly;

	rc = HYPERVISOR_grant_table_op(GNTTABOP_map_grant_ref, &op, 1);
	if (rc != 0 || op.status != GNTST_okay) {
		uk_pr_err("GNTTABOP_map_grant_ref failed: rc=%d status=%d\n",
			  rc, op.status);
		return rc != 0 ? rc : op.status;
	}

	entry->host_addr = host_addr;
	entry->handle = op.handle;
	return 0;
}

int gntmap_munmap(struct gntmap *map, unsigned long start_address, int count)
{
	int i, idx, rc;

	for (i = 0; i < count; i++) {
		idx = gntmap_find_entry(map,
					start_address + PAGE_SIZE * i);
		if (idx < 0) {
			uk_pr_err("gntmap: tried to munmap unknown page\n");
			return -EINVAL;
		}

		rc = gntmap_unmap_grant_ref(map, idx);
		if (rc)
			return rc;
	}

	return 0;
}

void *gntmap_map_grant_refs(struct gntmap *map, uint32_t count,
			    const uint32_t *domids, int domids_stride,
			    const uint32_t *refs, int writable)
{
	unsigned long addr;
	uint32_t i;
	int idx;

	if (!count)
		return NULL;

	(void)gntmap_set_max_grants(map, DEFAULT_MAX_GRANTS);

	addr = allocate_ondemand(count, 1);
	if (!addr)
		return NULL;

	if (do_map_zero(addr, count, map->a))
		return NULL;

	for (i = 0; i < count; i++) {
		idx = gntmap_find_free_entry(map);
		if (idx < 0 ||
		    gntmap_map_grant_ref(map, idx, addr + PAGE_SIZE * i,
					 domids[i * domids_stride], refs[i],
					 writable)) {
			(void)gntmap_munmap(map, addr, i);
			unmap_frames(addr + PAGE_SIZE * i, count - i);
			return NULL;
		}
	}

	return (void *)addr;
}

void gntmap_init(struct gntmap *map, struct uk_alloc *a)
{
	map->nentries = 0;
	map->entries = NULL;
	map->a = a;
}

void gntmap_fini(struct gntmap *map)
{
	int i;

	for (i = 0; i < map->nentries; i++) {
		if (gntmap_entry_used(map, i))
			(void)gntmap_unmap_grant_ref(map, i);
	}

	uk_free(map->a, map->entries);
	map->entries = NULL;
	map->nentries = 0;
}
