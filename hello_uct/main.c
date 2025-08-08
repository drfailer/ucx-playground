#include "ucx.h"
#include <bits/sockaddr.h>
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <ucp/api/ucp.h>
#include <ucp/api/ucp_def.h>
#include <ucs/config/types.h>
#include <unistd.h>

#define TRY(_instruction, ...)                                               \
    do {                                                                     \
        int err = _instruction;                                              \
        if (err < 0) {                                                       \
            fprintf(stderr, "[ERROR] at " __FILE__ ":%d: %s returned %d.\n", \
                    __LINE__, #_instruction, err);                           \
            if (sizeof(#__VA_ARGS__) > 1) {                                  \
                __VA_ARGS__;                                                 \
            } else {                                                         \
                return err;                                                  \
            }                                                                \
        }                                                                    \
    } while (0);

// misc ////////////////////////////////////////////////////////////////////////

void print_recv_msg(ucx_buf_t buf)
{
    char *msg = (char *)buf.mem;

    if (msg != NULL) {
        printf("data received: \"%s\".\n", msg);
    } else {
        printf("no data received, transmission not completed.\n");
    }
}

// run client & server /////////////////////////////////////////////////////////

int run_ucx_client(ucx_t *ucx)
{
    char     *msg = "Hello from client!";
    ucx_buf_t buf = {.mem = (void *)msg, .len = strlen(msg) + 1};

    TRY(ucx_send(ucx, buf));

    buf.len = 0;
    buf.mem = NULL;
    TRY(ucx_recv(ucx, &buf));
    print_recv_msg(buf);
    return 0;
}

int run_ucx_server(ucx_t *ucx)
{
    ucx_buf_t buf = {0};
    char     *msg = "Hello from server!";

    TRY(ucx_recv(ucx, &buf));
    print_recv_msg(buf);

    buf = (ucx_buf_t){.mem = msg, .len = strlen(msg) + 1};
    TRY(ucx_send(ucx, buf));

    return 0;
}

// main ////////////////////////////////////////////////////////////////////////

int main(int argc, char **argv)
{
    const char *target_server = NULL;
    uint16_t    port = 7070;

    if (argc == 2) {
        target_server = argv[1];
    }

    ucx_t ucx = ucx_create(target_server, port, UCT_IFACE_FLAG_AM_BCOPY);
    TRY(ucx_init(&ucx, "lo", "tcp", UCS_MEMORY_TYPE_HOST), goto cleanup);

    if (target_server == NULL) {
        run_ucx_server(&ucx);
    } else {
        run_ucx_client(&ucx);
    }
    barrier(&ucx);

cleanup:
    ucx_destroy(&ucx);
    return 0;
}
