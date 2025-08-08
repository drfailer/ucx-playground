#ifndef BYTES
#define BYTES
#include <stddef.h>
#include <stdlib.h>

typedef struct {
    char *mem;
    size_t len;
} bytes_t;

bytes_t bytes_create(size_t len);
void bytes_destroy(bytes_t *bytes);

#endif
