#include "../oob/oob.h"
#include "ucx.h"
#include <bits/sockaddr.h>
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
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
            if (sizeof(#__VA_ARGS__)) {                                      \
                __VA_ARGS__;                                                 \
            } else {                                                         \
                return err;                                                  \
            }                                                                \
        }                                                                    \
    } while (0);

// config //////////////////////////////////////////////////////////////////////

static const ucp_tag_t tag = 0x1337a880u;

// addresses echange ///////////////////////////////////////////////////////////

int send_server_addr(oob_t *oob, ucx_address_t addr)
{
    oob_buf_t buf = oob_buf_create_from_ptr(addr.val, addr.len);
    TRY(oob_send(*oob, buf));
    return 0;
}

int recv_server_addr(oob_t *oob, ucx_address_t *addr)
{
    oob_buf_t buf = {0};
    TRY(oob_recv(*oob, &buf));
    addr->len = buf.len;
    addr->val = (ucp_address_t *)buf.mem;
    return 0;
}

// run client & server /////////////////////////////////////////////////////////

int run_ucx_client(ucx_t ucx)
{
    int             ret = 0;
    ucx_endpoint_t *server_ep = ucx_endpoint_create(ucx, ucx.server_addr);

    // TODO: this will be done automatically
    bytes_t msg = ucx_package_addr(ucx.local_addr);
    TRY(ucx_send(ucx, msg, server_ep, tag), {
        ret = -1;
        goto free_msg;
    });
    TRY(ucx_recv(ucx, &msg, server_ep, tag), {
        ret = -1;
        goto free_msg;
    });

    char *str = 0;
    ucx_unpack_string(msg, &str);
    printf("client :: message from server: %s\n", str);
    free(str);

free_msg:
    bytes_destroy(&msg);
    ucx_endpoint_close(ucx, server_ep, 0);
    return ret;
}

int run_ucx_server(ucx_t ucx)
{
    int           ret = 0;
    bytes_t       msg = {0};
    ucx_address_t client_addr = {0};

    // receive client address
    TRY(ucx_recv(ucx, &msg, NULL, tag), {
        bytes_destroy(&msg);
        return -1;
    });
    ucx_unpack_addr(msg, &client_addr);
    bytes_destroy(&msg);

    // create the endpoint
    ucx_endpoint_t *client_ep = ucx_endpoint_create(ucx, client_addr);

    // send the message
    msg = ucx_package_string("Hello from server!");
    ucp_worker_progress(ucx.worker); // make sure the endpoint is ready
    TRY(ucx_send(ucx, msg, client_ep, tag), {
        ret = -1;
        goto out_cleanup;
    });
    TRY(ucx_endpoint_flush(ucx, client_ep), { ret = -1; });

out_cleanup:
    bytes_destroy(&msg);
    ucx_endpoint_close(ucx, client_ep, 0);
    free(client_addr.val);
    return ret;
}

// main ////////////////////////////////////////////////////////////////////////

int main(int argc, char **argv)
{
    const char *target_server = NULL;
    uint16_t    port = 7070;

    ucx_t ucx = ucx_data_create();
    ucx_data_init(&ucx);
    ucx.tag_mask = UINT64_MAX;

    if (argc == 2) {
        target_server = argv[1];
    }

    oob_t oob = oob_create(target_server, port, AF_INET);
    TRY(oob_connect(&oob));
    if (target_server == NULL) {
        TRY(send_server_addr(&oob, ucx.local_addr), goto cleanup);
        TRY(run_ucx_server(ucx));
    } else {
        TRY(recv_server_addr(&oob, &ucx.server_addr), goto cleanup);
        TRY(run_ucx_client(ucx));
    }

cleanup:
    ucx_data_destroy(ucx);
    return 0;
}
