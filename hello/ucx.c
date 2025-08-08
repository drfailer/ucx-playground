#include "ucx.h"
#include "bytes.h"
#include <pthread.h>
#include <string.h>

// ucx data ////////////////////////////////////////////////////////////////////

ucx_t ucx_data_create()
{
    ucx_t ucx;
    memset(&ucx, 0, sizeof(ucx));
    return ucx;
}

void ucx_data_destroy(ucx_t ucx)
{
    ucp_worker_release_address(ucx.worker, ucx.worker_attr.address);
    ucp_worker_destroy(ucx.worker);
    ucp_cleanup(ucx.ucp_context);
    ucp_config_release(ucx.config);
    free(ucx.server_addr.val);
}

int ucx_data_init(ucx_t *ucx)
{
    int err = ucp_config_read(NULL, NULL, &ucx->config);
    if (err != 0) {
        fprintf(stderr, "error: ucp_config_read (%s)\n",
                ucs_status_string(err));
        return -1;
    }

    ucp_params_t params = ucx_params_create("hello", sizeof(ucx_request_t));
    err = ucp_init(&params, ucx->config, &ucx->ucp_context);
    if (err != 0) {
        fprintf(stderr, "error: ucp_init (%s)\n", ucs_status_string(err));
        goto err_cleanup;
    }

    ucp_worker_params_t worker_params = {
        .field_mask = UCP_WORKER_PARAM_FIELD_THREAD_MODE,
        .thread_mode = UCS_THREAD_MODE_SINGLE,
    };
    err = ucp_worker_create(ucx->ucp_context, &worker_params, &ucx->worker);
    if (err != 0) {
        fprintf(stderr, "error: ucp_worker_create (%s)\n",
                ucs_status_string(err));
        goto err_cleanup;
    }

    ucx->worker_attr.field_mask = UCP_WORKER_ATTR_FIELD_ADDRESS;
    err = ucp_worker_query(ucx->worker, &ucx->worker_attr);
    if (err != 0) {
        fprintf(stderr, "error: ucp_worker_query (%s)\n",
                ucs_status_string(err));
        goto err_cleanup;
    }

    ucx->local_addr.len = ucx->worker_attr.address_length;
    ucx->local_addr.val = ucx->worker_attr.address;
    memset(&ucx->server_addr, 0, sizeof(ucx->server_addr));

    printf("[0x%x] local address length: %lu\n", (unsigned int)pthread_self(),
           ucx->local_addr.len);
    return 0;

err_cleanup:
    ucx_data_destroy(*ucx);

    return -1;
}

// handlers ////////////////////////////////////////////////////////////////////

static void request_init_handler(void *request)
{
    ucx_request_t *context = (ucx_request_t *)request;
    context->completed = 0;
}

static void send_handler(void *arg, ucs_status_t status, void *user_data)
{
    ucx_request_t *request = (ucx_request_t *)arg;
    char const    *str = user_data ? (char const *)user_data : "no data";
    request->completed = 1;
    printf("SEND [0x%x]: status = %d (%s), user_data = %s.\n",
           (unsigned int)pthread_self(), status, ucs_status_string(status),
           str);
}

static void recv_handler(void *request, ucs_status_t status,
                         const ucp_tag_recv_info_t *info, void *user_data)
{
    char const    *str = user_data ? (char const *)user_data : "no data";
    ucx_request_t *context = (ucx_request_t *)request;
    context->completed = 1;
    printf("RECV [0x%x]: status = %d (%s), info lengh = %ld, user_data = %s.\n",
           (unsigned int)pthread_self(), status, ucs_status_string(status),
           info->length, str);
}

static void error_handler(void *arg, ucp_ep_h ep, ucs_status_t status)
{
    (void)ep;
    ucs_status_t *arg_status = (ucs_status_t *)arg;
    printf("ERROR [0x%x]: status = %d (%s)\n", (unsigned int)pthread_self(),
           status, ucs_status_string(status));
    *arg_status = status;
}

// send and recv ///////////////////////////////////////////////////////////////

ucs_status_t ucx_send(ucx_t ucx, bytes_t msg, ucx_endpoint_t *ep, ucp_tag_t tag)
{
    ucp_request_param_t send_params = ucx_send_params_create(NULL);
    ucx_request_t      *request
        = ucp_tag_send_nbx(ep->ep, msg.mem, msg.len, tag, &send_params);
    return ucx_wait(ucx.worker, request);
}

ucs_status_t ucx_recv(ucx_t ucx, bytes_t *msg, ucx_endpoint_t *ep,
                      ucp_tag_t tag)
{
    ucs_status_t        status = UCS_OK;
    ucp_tag_recv_info_t info_tag;
    ucp_tag_message_h   msg_tag;
    ucx_request_t      *request;
    ucp_request_param_t recv_params;

    // pulling loop
    while (1) {
        msg_tag = ucp_tag_probe_nb(ucx.worker, tag, ucx.tag_mask, 1, &info_tag);
        if (msg_tag != NULL) {
            break;
        } else if (ucp_worker_progress(ucx.worker)) {
            continue;
        }

        if (ep != NULL) {
            status = ucp_worker_wait(ucx.worker);
            if (ep->status != UCS_OK) {
                return status;
            }
        }
    }
    bytes_destroy(msg);
    *msg = bytes_create(info_tag.length);
    recv_params = ucx_recv_params_create(NULL);
    request = ucp_tag_msg_recv_nbx(ucx.worker, msg->mem, msg->len, msg_tag,
                                   &recv_params);
    status = ucx_wait(ucx.worker, request);
    return UCS_OK;
}

// helper //////////////////////////////////////////////////////////////////////

ucs_status_t ucx_wait(ucp_worker_h ucp_worker, ucx_request_t *request)
{
    if (UCS_PTR_IS_ERR(request)) {
        return UCS_PTR_STATUS(request);
    }

    if (!UCS_PTR_IS_PTR(request)) {
        return UCS_OK;
    }

    ucs_status_t status = UCS_OK;
    while (!request->completed) {
        ucp_worker_progress(ucp_worker);
    }
    request->completed = 0;
    status = ucp_request_check_status(request);
    ucp_request_free(request);
    return status;
}

// endpoints ///////////////////////////////////////////////////////////////////

ucx_endpoint_t *ucx_endpoint_create(ucx_t ucx, ucx_address_t addr)
{
    ucx_endpoint_t *endpoint = malloc(sizeof(*endpoint));
    ucp_ep_params_t ep_params;

    endpoint->status = UCS_OK;
    ep_params = ucx_ep_params_create(addr.val, &endpoint->status);
    if (ucp_ep_create(ucx.worker, &ep_params, &endpoint->ep) != UCS_OK) {
        fprintf(stderr, "error: cannot create endpoint.");
        free(endpoint);
        return NULL;
    }
    return endpoint;
}

ucs_status_t ucx_endpoint_close(ucx_t ucx, ucx_endpoint_t *endpoint,
                                uint64_t flags)
{
    ucp_request_param_t param;
    ucs_status_t        status;
    void               *close_req;
    param.op_attr_mask = UCP_OP_ATTR_FIELD_FLAGS;
    param.flags = flags;

    close_req = ucp_ep_close_nbx(endpoint->ep, &param);
    if (UCS_PTR_IS_PTR(close_req)) {
        do {
            ucp_worker_progress(ucx.worker);
            status = ucp_request_check_status(close_req);
        } while (status == UCS_INPROGRESS);
        ucp_request_free(close_req);
    } else {
        status = UCS_PTR_STATUS(close_req);
    }
    free(endpoint);
    return status;
}

ucs_status_t ucx_endpoint_flush(ucx_t ucx, ucx_endpoint_t *ep)
{
    ucp_request_param_t param;
    void               *request;

    param.op_attr_mask = 0;
    request = ucp_ep_flush_nbx(ep->ep, &param);
    if (request == NULL) {
        return UCS_OK;
    }

    if (UCS_PTR_IS_ERR(request)) {
        return UCS_PTR_STATUS(request);
    }

    ucs_status_t status;
    do {
        ucp_worker_progress(ucx.worker);
        status = ucp_request_check_status(request);
    } while (status == UCS_INPROGRESS);
    ucp_request_free(request);
    return status;
}

// params //////////////////////////////////////////////////////////////////////

ucp_params_t ucx_params_create(const char *name, size_t request_size)
{
    return (ucp_params_t){
        .field_mask = UCP_PARAM_FIELD_FEATURES | UCP_PARAM_FIELD_REQUEST_SIZE
                      | UCP_PARAM_FIELD_REQUEST_INIT | UCP_PARAM_FIELD_NAME,
        .features = UCP_FEATURE_TAG | UCP_FEATURE_WAKEUP,
        .request_size = request_size,
        .request_init = &request_init_handler,
        .name = name,
    };
}

ucp_ep_params_t ucx_ep_params_create(ucp_address_t *address, void *user_data)
{
    return (ucp_ep_params_t){
        .field_mask = UCP_EP_PARAM_FIELD_REMOTE_ADDRESS
                      | UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE
                      | UCP_EP_PARAM_FIELD_USER_DATA,
        .address = address,
        .err_mode = UCP_ERR_HANDLING_MODE_NONE,
        .user_data = user_data,
    };
}

ucp_ep_params_t ucx_ep_params_create_with_err_handler(ucp_address_t *address,
                                                      void *error_handler_arg,
                                                      void *user_data)
{
    return (ucp_ep_params_t){
        .field_mask = UCP_EP_PARAM_FIELD_REMOTE_ADDRESS
                      | UCP_EP_PARAM_FIELD_ERR_HANDLING_MODE
                      | UCP_EP_PARAM_FIELD_ERR_HANDLER
                      | UCP_EP_PARAM_FIELD_USER_DATA,
        .address = address,
        .err_mode = UCP_ERR_HANDLING_MODE_PEER,
        .err_handler.cb = &error_handler,
        .err_handler.arg = error_handler_arg,
        .user_data = user_data,
    };
}

ucp_request_param_t ucx_recv_params_create(void *user_data)
{
    // UCP_OP_ATTR_FLAG_NO_IMM_CMPL make sure that the callback is called
    return (ucp_request_param_t){
        .op_attr_mask = UCP_OP_ATTR_FIELD_CALLBACK | UCP_OP_ATTR_FIELD_DATATYPE
                        | UCP_OP_ATTR_FIELD_USER_DATA
                        | UCP_OP_ATTR_FLAG_NO_IMM_CMPL,
        .cb.recv = &recv_handler,
        .datatype = ucp_dt_make_contig(1),
        .user_data = user_data,
    };
}

ucp_request_param_t ucx_send_params_create(void *user_data)
{
    // UCP_OP_ATTR_FLAG_NO_IMM_CMPL make sure that the callback is called
    return (ucp_request_param_t){
        .op_attr_mask = UCP_OP_ATTR_FIELD_CALLBACK | UCP_OP_ATTR_FIELD_USER_DATA
                        | UCP_OP_ATTR_FIELD_DATATYPE
                        | UCP_OP_ATTR_FIELD_MEMORY_TYPE
                        | UCP_OP_ATTR_FLAG_NO_IMM_CMPL,
        .cb.send = &send_handler,
        .datatype = ucp_dt_make_contig(1),
        .user_data = user_data,
        .memory_type = UCS_MEMORY_TYPE_HOST,
    };
}

// pack and unpack functions ///////////////////////////////////////////////////

bytes_t ucx_package_addr(ucx_address_t addr)
{
    bytes_t bytes;
    bytes.len = sizeof(addr.len) + addr.len;
    bytes.mem = malloc(bytes.len);
    memcpy(bytes.mem, &addr.len, sizeof(addr.len));
    memcpy(bytes.mem + sizeof(addr.len), addr.val, addr.len);
    return bytes;
}

void ucx_unpack_addr(bytes_t bytes, ucx_address_t *addr)
{
    free(addr->val);
    memcpy(&addr->len, bytes.mem, sizeof(addr->len));
    addr->val = malloc(addr->len);
    memcpy(addr->val, bytes.mem + sizeof(addr->len), addr->len);
}

// would be better with a real string type
bytes_t ucx_package_string(char const *str)
{
    size_t  str_len = strlen(str) + 1;
    bytes_t msg = bytes_create(sizeof(str_len) + str_len);
    memcpy(msg.mem, &str_len, sizeof(str_len));
    memcpy(msg.mem + sizeof(str_len), str, str_len);
    return msg;
}

void ucx_unpack_string(bytes_t bytes, char **str)
{
    size_t str_len = 0;
    memcpy(&str_len, bytes.mem, sizeof(str_len));
    *str = realloc(*str, str_len);
    memcpy(*str, bytes.mem + sizeof(str_len), str_len);
}
