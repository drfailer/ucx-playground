#ifndef OOB_OOB
#define OOB_OOB
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
// #define OOB_DEBUG

typedef enum {
    OOB_MODE_SERVER,
    OOB_MODE_CLIENT,
} oob_mode_t;

typedef struct {
    char  *mem;
    size_t len;
    size_t cap;
} oob_buf_t;

typedef struct {
    int         sockfd;
    oob_mode_t  mode;
    char const *server;
    uint16_t    port;
    sa_family_t af;
    int send_flags;
    int recv_flags;
} oob_t;

oob_t oob_create(char const *server, uint16_t port, sa_family_t af);
void oob_destroy(oob_t *oob);

int oob_connect(oob_t *oob);
int oob_send(oob_t oob, oob_buf_t buf);
int oob_recv(oob_t oob, oob_buf_t *buf);

oob_buf_t oob_buf_create_from_bytes(char const *bytes, size_t n);
void oob_buf_destroy(oob_buf_t *buf);
void oob_buf_reset(oob_buf_t *buf);
int oob_buf_resize(oob_buf_t *buf, size_t n);
oob_buf_t oob_buf_create_from_ptr(void *ptr, size_t n);

#endif
