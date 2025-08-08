#include "oob.h"
#include <netdb.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define error(...) fprintf(stderr, "[OOB ERROR]: " __VA_ARGS__);
#ifdef OOB_DEBUG
#define debug(...) fprintf(stderr, "[OOB INFO]: " __VA_ARGS__);
#else
#define debug(...)
#endif

static inline void oob_close(oob_t *oob)
{
    if (oob->sockfd < 0)
        return;
    close(oob->sockfd);
    oob->sockfd = -1;
}

static int oob_getaddrinfo(oob_t *oob, struct addrinfo **ai)
{
    struct addrinfo hints = {
        .ai_flags = (oob->mode == OOB_MODE_SERVER) ? AI_PASSIVE : 0,
        .ai_family = oob->af,
        .ai_socktype = SOCK_STREAM,
    };
    char service[8];
    snprintf(service, 8, "%u", oob->port);
    return getaddrinfo(oob->server, service, &hints, ai);
}

static int oob_connect_client(int sockfd, struct addrinfo *addr_info)
{
    return connect(sockfd, addr_info->ai_addr, addr_info->ai_addrlen);
}

static int oob_connect_server(int *sockfd, struct addrinfo *addr_info)
{
    int optval = 1;
    int sock_listen = *sockfd;
    int ret = 0;

    ret = setsockopt(sock_listen, SOL_SOCKET, SO_REUSEADDR, &optval,
                     sizeof(optval));
    if (ret < 0) {
        return ret;
    }

    if (bind(sock_listen, addr_info->ai_addr, addr_info->ai_addrlen) != 0) {
        return 1;
    }

    listen(sock_listen, 0);
    if (ret < 0) {
        return ret;
    }

    *sockfd = accept(sock_listen, NULL, NULL);
    close(sock_listen);
    return 0;
}

bool oob_connected(oob_t oob) { return oob.sockfd > 0; }

int oob_connect(oob_t *oob)
{
    struct addrinfo *addr_infos, *it;
    int              ret = 0;

    if (0 > oob_getaddrinfo(oob, &addr_infos)) {
        error("oob_getaddrinfo failed.\n");
        return -1;
    }

    for (it = addr_infos; it != NULL; it = it->ai_next) {
        oob->sockfd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (oob->sockfd < 0)
            continue;

        if (oob->mode == OOB_MODE_SERVER) {
            if ((ret = oob_connect_server(&oob->sockfd, it)) != 1) {
                break;
            }
        } else {
            if (oob_connect_client(oob->sockfd, it) == 0) {
                break;
            }
        }
        oob_close(oob);
    }
    freeaddrinfo(addr_infos);

    if (ret != 0 && oob->sockfd > 0) {
        oob_close(oob);
    }

    if (oob->sockfd < 0) {
        error("unable to create connection on %s:%d.\n", oob->server,
              oob->port);
        return -1;
    }
    debug("connection successful to %s:%d.\n", oob->server, oob->port);
    return 0;
}

int oob_send(oob_t oob, oob_buf_t buf)
{
    debug("oob send\n");
    if (sizeof(buf.len)
        != send(oob.sockfd, &buf.len, sizeof(buf.len), oob.send_flags)) {
        error("unable to send buffer length.\n");
        return -1;
    }
    debug("buffer length sent (%ld).\n", buf.len);

    if ((ssize_t)buf.len
        != send(oob.sockfd, buf.mem, buf.len, oob.recv_flags)) {
        error("unable to send buffer data.\n");
        return -1;
    }
    debug("buffer data sent (%p).\n", buf.mem);
    return 0;
}

int oob_recv(oob_t oob, oob_buf_t *buf)
{
    debug("oob receive\n");
    if (sizeof(buf->len)
        != recv(oob.sockfd, &buf->len, sizeof(buf->len), oob.recv_flags)) {
        error("unable to receive buffer length.\n");
        return -1;
    }
    debug("buffer length received (%ld).\n", buf->len);

    // make sure the buffer has the write size
    if (0 != oob_buf_resize(buf, buf->len)) {
        error("oob_recv failed to allocate the reception buffer.\n");
        return -1;
    }

    if ((ssize_t)buf->len
        != recv(oob.sockfd, buf->mem, buf->len, oob.recv_flags)) {
        error("unable to receive buffer data.\n");
        return -1;
    }
    debug("buffer data received (%p).\n", buf->mem);
    return 0;
}

oob_t oob_create(char const *server, uint16_t port, sa_family_t af)
{
    return (oob_t){
        .sockfd = -1,
        .mode = (server == NULL) ? OOB_MODE_SERVER : OOB_MODE_CLIENT,
        .server = server,
        .port = port,
        .af = af,
    };
}

void oob_destroy(oob_t *oob)
{
    oob_close(oob);
    memset(oob, 0, sizeof(*oob));
}

/*
 * Create a new buffer that will contain a copy of the given bytes.
 */
oob_buf_t oob_buf_create_from_bytes(char const *bytes, size_t n)
{
    oob_buf_t buf;
    buf.mem = malloc(n);
    buf.len = n;
    buf.cap = n;
    memcpy(buf.mem, bytes, n);
    return buf;
}

/*
 * Create a buffer from an existing pointer (no memory allocation);
 */
oob_buf_t oob_buf_create_from_ptr(void *ptr, size_t n)
{
    return (oob_buf_t){
        .mem = ptr,
        .len = n,
        .cap = n,
    };
}

void oob_buf_destroy(oob_buf_t *buf)
{
    free(buf->mem);
    buf->mem = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void oob_buf_reset(oob_buf_t *buf)
{
    buf->mem = NULL;
    buf->len = 0;
    buf->cap = 0;
}

int oob_buf_resize(oob_buf_t *buf, size_t n)
{
    if (buf->cap < n) {
        debug("allocating buffer memory.\n");
        buf->mem = realloc(buf->mem, n);
        buf->cap = n;
    }
    buf->len = n;
    return buf->mem != NULL ? 0 : -1;
}
