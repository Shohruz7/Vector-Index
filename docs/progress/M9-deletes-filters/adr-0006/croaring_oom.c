#include <roaring/roaring.h>
#include <roaring/memory.h>
#include <stdio.h>
#include <stdlib.h>
static int left = 1 << 30;
static void* m(size_t n) { return left-- > 0 ? malloc(n) : NULL; }
static void* r(void* p, size_t n) { return left-- > 0 ? realloc(p, n) : NULL; }
int main(void) {
  roaring_memory_t h = {m, r, calloc, free, 0, 0};
  roaring_bitmap_t* warm = roaring_bitmap_create(); roaring_init_memory_hook(h);
  roaring_bitmap_t* b = roaring_bitmap_create(); (void)warm;
  left = 6; for (unsigned i = 0; i < 5000; ++i) roaring_bitmap_add(b, i * 2);
  printf("survived, cardinality %llu\n", (unsigned long long)roaring_bitmap_get_cardinality(b)); }
