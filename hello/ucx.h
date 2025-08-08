#ifndef UCX
#define UCX
#include "bytes.h"
#include <stdint.h>
#include <ucp/api/ucp.h>
#include <ucp/api/ucp_def.h>

typedef struct {
    uint64_t len;
    ucp_address_t *val;
} ucx_address_t;

typedef struct ucx_endpoint {
    ucx_address_t peer_addr;
    ucs_status_t status;
    ucp_ep_h ep;
} ucx_endpoint_t;

typedef struct {
    ucp_config_t *config;
    ucp_context_h ucp_context;
    ucp_worker_h worker;
    ucp_worker_attr_t worker_attr;
    ucx_address_t local_addr;
    ucx_address_t server_addr; // only used by clients
    ucp_tag_t tag_mask;
    struct {
        char const *server;
        uint16_t port;
    } oob;
} ucx_t;

typedef struct {
    int completed;
} ucx_request_t;

ucx_t ucx_data_create();
void ucx_data_destroy(ucx_t data);
int ucx_data_init(ucx_t *ucx);

ucs_status_t ucx_send(ucx_t ucx, bytes_t msg, ucx_endpoint_t *ep,
                      ucp_tag_t tag);
ucs_status_t ucx_recv(ucx_t ucx, bytes_t *msg, ucx_endpoint_t *ep,
                      ucp_tag_t tag);

ucs_status_t ucx_wait(ucp_worker_h ucp_worker, ucx_request_t *request);

ucx_endpoint_t *ucx_endpoint_create(ucx_t ucx, ucx_address_t addr);
ucs_status_t ucx_endpoint_close(ucx_t ucx, ucx_endpoint_t *endpoint,
                                uint64_t flags);
ucs_status_t ucx_endpoint_flush(ucx_t ucx, ucx_endpoint_t *ep);

ucp_params_t ucx_params_create(const char *name, size_t request_size);
ucp_ep_params_t ucx_ep_params_create(ucp_address_t *address, void *user_data);
ucp_ep_params_t ucx_ep_params_create_with_err_handler(ucp_address_t *address,
                                                      void *error_handler_arg,
                                                      void *user_data);
ucp_request_param_t ucx_recv_params_create(void *user_data);
ucp_request_param_t ucx_send_params_create(void *user_data);

bytes_t ucx_package_addr(ucx_address_t addr);
void ucx_unpack_addr(bytes_t bytes, ucx_address_t *addr);
bytes_t ucx_package_string(char const *str);
void ucx_unpack_string(bytes_t bytes, char **str);

#endif
