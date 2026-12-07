"""Instrument disposable source copies only. GCC cleanup handles early returns."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1]) / 'libass'
groups = {
    'ass_bitmap': 'ass_outline_to_bitmap ass_synth_blur border_edge_line border_distance_line '
                  'border_mask_distances ass_border_depth_begin ass_border_depth_end',
    'ass_render': 'ass_outline_construct ass_bitmap_construct ass_composite_construct '
                  'bitmap_max_into ring_subtract_covered render_bitmap_rgba',
    'ass_cache': 'ass_cache_get',
    'gradient': 'ass_mangetsu_gradient_sample_depth ass_gradient_slide_sample_border',
}
names = ' '.join(groups.values()).split()
header = """
#include <stdint.h>
#include <time.h>
typedef struct { uint64_t start, children; int id; } Probe;
extern uint64_t calls[], elapsed[], nested, hits, misses, cuts, peak, fields, reused;
extern uint64_t boundary_hits, boundary_cuts, boundary_peak;
static inline uint64_t ticks(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}
static inline void finish_probe(Probe *p) {
    if (!p->start) return;
    uint64_t total = ticks() - p->start;
    elapsed[p->id] += total - (nested - p->children);
    nested = p->children + total;
}
"""
for file, funcs in groups.items():
    path = root / (file + '.c')
    src = path.read_text()
    for name in funcs.split():
        idx = names.index(name)
        sample = 256 if file == 'gradient' else 1
        code = f"""
    Probe probe __attribute__((cleanup(finish_probe))) = {{
        calls[{idx}]++ % {sample} ? 0 : ticks(), nested, {idx}
    }};
"""
        src, count = re.subn(r'\b' + name + r'\([^;{}]*\)\s*\n\{', lambda m: m[0]+code, src)
        assert count == 1, (name, count)
    if file == 'ass_cache':
        src = src.replace('desc->key_move_func(NULL, key);\n\n            return',
                          'desc->key_move_func(NULL, key); hits++;\n\n            return')
        src = src.replace('item = malloc(key_offs', 'misses++; item = malloc(key_offs')
        src = src.replace('destroy_item(cache->desc, item);\n    } while',
                          'cuts++; destroy_item(cache->desc, item);\n    } while')
        src = src.replace('    return value;\n}', '''    if (cache->cache_size > peak)
        peak = cache->cache_size;
    return value;
}''')
        assert all(x in src for x in ('hits++', 'misses++', 'cuts++', 'peak = cache'))
    if file == 'ass_bitmap':
        src = src.replace('memcpy(dist, entry->distance,', 'boundary_hits++; memcpy(dist, entry->distance,')
        src = src.replace('cache->bytes -= entry->bytes;', 'boundary_cuts++; cache->bytes -= entry->bytes;')
        src = src.replace('cache->bytes += bytes;', '''cache->bytes += bytes;
    if (cache->bytes > boundary_peak) boundary_peak = cache->bytes;''')
        src = src.replace('if (reuse_inner) {', 'if (reuse_inner) { reused++;')
        src = src.replace('map->next = NULL;', 'fields++; map->next = NULL;')
    path.write_text(header + src)

Path(sys.argv[2]).write_text(header + """
#include <stdio.h>
#include <stdlib.h>
uint64_t calls[64], elapsed[64], nested, hits, misses, cuts, peak, fields, reused;
uint64_t boundary_hits, boundary_cuts, boundary_peak;
static uint64_t allocs, bytes, alloc_ns;
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
#define WRAP(name, params, args, size) \\
void *__wrap_##name params { \\
    uint64_t t = ticks(); void *ptr = __real_##name args; \\
    alloc_ns += ticks() - t; if (ptr) { allocs++; bytes += size; } return ptr; }
WRAP(malloc, (size_t n), (n), n)
WRAP(calloc, (size_t n, size_t s), (n,s), n*s)
WRAP(realloc, (void *p, size_t n), (p,n), n)
__attribute__((destructor)) static void report(void) {
    const char *labels[] = {""" + ','.join(f'"{n}"' for n in names) + r"""};
    for (int i = 0; i < sizeof(labels)/sizeof(*labels); i++)
        fprintf(stderr, "%s %lu %lu\n", labels[i], calls[i], elapsed[i]);
    fprintf(stderr, "stats %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n",
            hits, misses, cuts, peak, fields, reused, allocs, bytes, alloc_ns,
            boundary_hits, boundary_cuts, boundary_peak);
}
""")
