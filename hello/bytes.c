#include "bytes.h"

bytes_t bytes_create(size_t len) {
    return (bytes_t){
        .mem = malloc(len),
        .len = len,
    };
}

void bytes_destroy(bytes_t *bytes) {
    free(bytes->mem);
    bytes->mem = 0;
    bytes->len = 0;
}
