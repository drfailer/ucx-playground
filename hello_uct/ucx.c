#include "ucx.h"
#include "../oob/oob.h"
#include <assert.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <string.h>
#include <ucs/sys/compiler_def.h>
#include <uct/api/uct.h>

// static address for active message handlers
static void *desc_holder = NULL;

// tl: transport layer
// md: memory domain
// am: active message

#define error(...) fprintf(stderr, "[UCX ERROR]: " __VA_ARGS__);

#ifdef UCX_DEBUG
#define debug(...) fprintf(stderr, "[UCX INFO]: " __VA_ARGS__);
#else
#define debug(...)
#endif

#define TRY(_instruction, ret, ...)                                         \
    do {                                                                    \
        ret = _instruction;                                                 \
        if (ret < 0) {                                                      \
            error("%s returned %d <%s:%d>\n", #_instruction, ret, __FILE__, \
                  __LINE__);                                                \
            if (sizeof(#__VA_ARGS__) > 1) {                                 \
                __VA_ARGS__;                                                \
            } else {                                                        \
                return ret;                                                 \
            }                                                               \
        }                                                                   \
    } while (0);

// ucx /////////////////////////////////////////////////////////////////////////

ucx_t ucx_create(char const *server, uint16_t port, int am_type)
{
    return (ucx_t){
        .am_type = am_type,
        .oob = oob_create(server, port, AF_INET),
    };
}

void ucx_destroy(ucx_t *ucx)
{
    free(ucx->ep.addr);
    if (ucx->ep.data)
        uct_ep_destroy(ucx->ep.data);
    free(ucx->peer.dev_addr);
    free(ucx->dev_addr);
    free(ucx->peer.iface_addr);
    free(ucx->iface_addr);
    if (ucx->md)
        uct_md_close(ucx->md);
    if (ucx->iface)
        uct_iface_close(ucx->iface);
    if (ucx->worker)
        uct_worker_destroy(ucx->worker);
    if (ucx->async_context)
        ucs_async_context_destroy(ucx->async_context);
    oob_destroy(&ucx->oob);
    /* The following is important to avoid double free on error */
    memset(ucx, 0, sizeof(*ucx));
}

// am recv hanlder /////////////////////////////////////////////////////////////

static ucs_status_t am_recv_handler(void *arg, void *data, size_t length,
                                    unsigned flags)
{
    (void)arg;
    recv_desc_t *rdesc;

    debug("The recv am handler has been called.\n");

    if (flags & UCT_CB_PARAM_FLAG_DESC) {
        rdesc = (recv_desc_t *)data - 1;
        /* Hold descriptor to release later and return UCS_INPROGRESS */
        rdesc->is_uct_desc = 1;
        rdesc->buf.len = 0;
        rdesc->buf.mem = NULL;
        desc_holder = rdesc;
        return UCS_INPROGRESS;
    }

    /* We need to copy-out data and return UCS_OK if want to use the data
     * outside the callback */
    rdesc = malloc(sizeof(*rdesc));
    rdesc->is_uct_desc = 0;
    rdesc->buf.len = length;
    rdesc->buf.mem = malloc(length);
    memcpy(rdesc->buf.mem, data, length);
    desc_holder = rdesc;
    return UCS_OK;
}

// internal oob communications /////////////////////////////////////////////////

static ucs_status_t sendrecv(oob_t oob, const void *sbuf, size_t slen,
                             void **rbuf)
{
    oob_buf_t buf = oob_buf_create_from_ptr((void *)sbuf, slen);
    if (0 > oob_send(oob, buf)) {
        error("cannot send address.\n");
        goto out_err;
    }
    debug("address sent.\n");

    oob_buf_reset(&buf);
    if (0 > oob_recv(oob, &buf)) {
        error("cannot receive address.\n");
        goto out_err;
    }
    *rbuf = buf.mem; // use the buffer memory directly to avoid useless copy
    debug("address received.\n");
    return UCS_OK;

out_err:
    return UCS_ERR_REJECTED;
}

static ucs_status_t exchange_addresses(ucx_t *ucx)
{
    ucs_status_t ret = UCS_OK;

    /* Get device address */
    if (ucx->iface_attr.device_addr_len > 0) {
        TRY(sendrecv(ucx->oob, ucx->dev_addr, ucx->iface_attr.device_addr_len,
                     (void **)&ucx->peer.dev_addr),
            ret);
    }

    if (ucx->iface_attr.iface_addr_len > 0) {
        TRY(sendrecv(ucx->oob, ucx->iface_addr, ucx->iface_attr.iface_addr_len,
                     (void **)&ucx->peer.iface_addr),
            ret);
    }
    return UCS_OK;
}

// endpoint ////////////////////////////////////////////////////////////////////

static ucs_status_t ucx_create_ep(ucx_t *ucx)
{
    ucs_status_t    ret = UCS_OK;
    uct_ep_params_t ep_params;

    ep_params.field_mask = UCT_EP_PARAM_FIELD_IFACE;
    ep_params.iface = ucx->iface;
    if (ucx->iface_attr.cap.flags & UCT_IFACE_FLAG_CONNECT_TO_EP) {
        ucx->ep.addr = (uct_ep_addr_t *)calloc(1, ucx->iface_attr.ep_addr_len);

        TRY(uct_ep_create(&ep_params, &ucx->ep.data), ret,
            goto err_free_ep_addr);
        TRY(uct_ep_get_address(ucx->ep.data, ucx->ep.addr), ret,
            goto err_free_ep);
        TRY(sendrecv(ucx->oob, ucx->ep.addr, ucx->iface_attr.ep_addr_len,
                     (void **)&ucx->peer.ep_addr),
            ret, goto err_free_ep);
        TRY(uct_ep_connect_to_ep(ucx->ep.data, ucx->peer.dev_addr,
                                 ucx->peer.ep_addr),
            ret, goto err_free_ep);
        if (barrier(ucx)) {
            ret = UCS_ERR_IO_ERROR;
            goto err_free_ep;
        }
    } else if (ucx->iface_attr.cap.flags & UCT_IFACE_FLAG_CONNECT_TO_IFACE) {
        /* Create an endpoint which is connected to a remote interface */
        ep_params.field_mask
            |= UCT_EP_PARAM_FIELD_DEV_ADDR | UCT_EP_PARAM_FIELD_IFACE_ADDR;
        ep_params.dev_addr = ucx->peer.dev_addr;
        ep_params.iface_addr = ucx->peer.iface_addr;
        TRY(uct_ep_create(&ep_params, &ucx->ep.data), ret,
            goto err_free_ep_addr);
    } else {
        return UCS_ERR_UNSUPPORTED;
    }
    return UCS_OK;

err_free_ep_addr:
    free(ucx->ep.addr);
    ucx->ep.addr = NULL;
err_free_ep:
    uct_ep_destroy(ucx->ep.data);
    ucx->ep.data = NULL;
    return ret;
}

// init ////////////////////////////////////////////////////////////////////////

static ucs_status_t md_init(uct_component_h cmpt, char const *name,
                            uct_md_t **md, uct_md_attr_t *md_attr)
{
    ucs_status_t     ret = UCS_OK;
    uct_md_config_t *md_config; // used temporarily

    ret = uct_md_config_read(cmpt, NULL, NULL, &md_config);
    if (ret != UCS_OK) {
        return ret;
    }

    ret = uct_md_open(cmpt, name, md_config, md);
    if (ret != UCS_OK) {
        goto err_config_release;
    }

    ret = uct_md_query(*md, md_attr);
    if (ret != UCS_OK) {
        goto err_config_release;
    }

err_config_release:
    uct_config_release(md_config);
    return ret;
}

int md_supports_mem_type(uct_md_attr_t md_attr, ucs_memory_type_t mt)
{
    return md_attr.cap.reg_mem_types & UCS_BIT(mt);
}

static bool md_has_dev_and_tl(uct_md_t *md, char const *dev_name,
                              char const *tl_name)
{
    bool                    tl_found = 0;
    ucs_status_t            ret = 0;
    uct_tl_resource_desc_t *tl_resources;
    unsigned                nb_tl_resources;

    TRY(uct_md_query_tl_resources(md, &tl_resources, &nb_tl_resources), ret,
        { return 0; });
    for (size_t i = 0; i < nb_tl_resources; ++i) {
        uct_tl_resource_desc_t tl = tl_resources[i];
        if (!strcmp(dev_name, tl.dev_name) && !strcmp(tl_name, tl.tl_name)) {
            tl_found = 1;
            break;
        }
    }
    uct_release_tl_resource_list(tl_resources);
    return tl_found;
}

static ucs_status_t lookup_tl_in_component(uct_component_h      cmpt,
                                           uct_component_attr_t cmpt_attr,
                                           char const          *dev_name,
                                           char const          *tl_name,
                                           ucs_memory_type_t mt, uct_md_t **md,
                                           uct_md_attr_t *md_attr)
{
    ucs_status_t ret = UCS_OK;

    for (size_t i = 0; i < cmpt_attr.md_resource_count; ++i) {
        TRY(md_init(cmpt, cmpt_attr.md_resources[i].md_name, md, md_attr), ret);
        if (md_has_dev_and_tl(*md, dev_name, tl_name)) {
            if (md_supports_mem_type(*md_attr, mt)) {
                return UCS_OK;
            }
            fprintf(stderr, "error: memory type unsuported %s:%s.\n", dev_name,
                    tl_name);
        }
        uct_md_close(*md);
        *md = NULL;
    }
    return UCS_OK;
}

static ucs_status_t tl_lookup(char const *dev_name, char const *tl_name,
                              ucs_memory_type_t mt, uct_md_t **md,
                              uct_md_attr_t *md_attr)
{
    uct_component_h     *cmpts;
    uct_component_attr_t cmpt_attr;
    unsigned             nb_components;
    ucs_status_t         ret;
    // Note: if this is not large enough, the program will crash
    uct_md_resource_desc_t buf[MAX_MD_RESSOURCES];

    *md = NULL;

    TRY(uct_query_components(&cmpts, &nb_components), ret);
    for (size_t i = 0; i < nb_components; ++i) {
        // get memory domain ressources
        cmpt_attr.field_mask = UCT_COMPONENT_ATTR_FIELD_MD_RESOURCE_COUNT
                               | UCT_COMPONENT_ATTR_FIELD_MD_RESOURCES;
        cmpt_attr.md_resources = buf;
        TRY(uct_component_query(cmpts[i], &cmpt_attr), ret,
            goto free_component_list);
        ret = lookup_tl_in_component(cmpts[i], cmpt_attr, dev_name, tl_name, mt,
                                     md, md_attr);
        if (ret == UCS_OK && *md != NULL) {
            goto free_component_list;
        }
    }

    if (*md == NULL) {
        error("%s:%s not found.\n", dev_name, tl_name);
        ret = UCS_ERR_UNSUPPORTED;
    }

free_component_list:
    uct_release_component_list(cmpts);
    return ret;
}

static ucs_status_t init_interface(ucx_t *ucx, char const *dev_name,
                                   char const       *tl_name,
                                   ucs_memory_type_t mem_type)
{
    ucs_status_t ret = UCS_OK;

    TRY(tl_lookup(dev_name, tl_name, mem_type, &ucx->md, &ucx->md_attr), ret);

    uct_iface_config_t *config;
    uct_iface_params_t  iface_params = {
         .field_mask
        = UCT_IFACE_PARAM_FIELD_OPEN_MODE | UCT_IFACE_PARAM_FIELD_DEVICE
          | UCT_IFACE_PARAM_FIELD_STATS_ROOT | UCT_IFACE_PARAM_FIELD_RX_HEADROOM
          | UCT_IFACE_PARAM_FIELD_CPU_MASK,
         .open_mode = UCT_IFACE_OPEN_MODE_DEVICE,
         .mode.device.tl_name = tl_name,
         .mode.device.dev_name = dev_name,
         .stats_root = NULL,
         .rx_headroom = sizeof(recv_desc_t),
    };
    UCS_CPU_ZERO(&iface_params.cpu_mask);

    TRY(uct_md_iface_config_read(ucx->md, tl_name, NULL, NULL, &config), ret,
        goto err_close_md);

    assert(ucx->iface == NULL);
    TRY(uct_iface_open(ucx->md, ucx->worker, &iface_params, config,
                       &ucx->iface),
        ret, {
            uct_config_release(config);
            goto err_close_iface;
        });
    uct_config_release(config);

    /* Enable progress on the interface */
    uct_iface_progress_enable(ucx->iface,
                              UCT_PROGRESS_SEND | UCT_PROGRESS_RECV);

    /* Get interface attributes */
    TRY(uct_iface_query(ucx->iface, &ucx->iface_attr), ret,
        goto err_close_iface);

    ret = UCS_ERR_UNSUPPORTED;
    if (ucx->iface_attr.cap.flags & ucx->am_type) {
        if (ucx->am_type == UCT_IFACE_FLAG_AM_SHORT
            && mem_type != UCS_MEMORY_TYPE_CUDA) {
            fprintf(stderr,
                    "error: UCT_IFACE_FLAG_AM_SHORT requires cuda memory");
            goto err_close_iface;
        }
        return UCS_OK;
    }

err_close_iface:
    uct_iface_close(ucx->iface);
    ucx->iface = NULL;
err_close_md:
    uct_md_close(ucx->md);
    ucx->md = NULL;
    return ret;
}

ucs_status_t ucx_init(ucx_t *ucx, char const *dev_name, char const *tl_name,
                      ucs_memory_type_t mem_type)
{
    ucs_status_t ret = UCS_OK;
    TRY(ucs_async_context_create(UCS_ASYNC_MODE_THREAD_SPINLOCK,
                                 &ucx->async_context),
        ret);
    TRY(uct_worker_create(ucx->async_context, UCS_THREAD_MODE_SINGLE,
                          &ucx->worker),
        ret, goto err_ucx_destroy);
    TRY(init_interface(ucx, dev_name, tl_name, mem_type), ret,
        goto err_ucx_destroy);

    /* Set active message handler */
    uint8_t id = 0;
    TRY(uct_iface_set_am_handler(ucx->iface, id, am_recv_handler, NULL, 0), ret,
        goto err_ucx_destroy);

    ucx->oob.recv_flags = MSG_WAITALL;
    TRY(oob_connect(&ucx->oob), ret, {
        ret = UCS_ERR_NOT_CONNECTED;
        goto err_ucx_destroy;
    });

    // TODO: this is connected mode. For non connected mode, the step
    //       "exchange_addresses" should only send or receive the server
    //       address. Then when the client will send data to the server, it will
    //       send its address first, then the data, and the server will be able
    //       to respond to multiple clients.
    // Note: to gain time, we might affect a small id to each client and build
    //       an address table during the initialization.

    ucx->dev_addr = calloc(1, ucx->iface_attr.device_addr_len);
    TRY(uct_iface_get_device_address(ucx->iface, ucx->dev_addr), ret,
        goto err_ucx_destroy);
    ucx->iface_addr = calloc(1, ucx->iface_attr.iface_addr_len);
    TRY(uct_iface_get_address(ucx->iface, ucx->iface_addr), ret,
        goto err_ucx_destroy);
    TRY(exchange_addresses(ucx), ret, goto err_ucx_destroy);

    if (!uct_iface_is_reachable(ucx->iface, ucx->peer.dev_addr,
                                ucx->peer.iface_addr)) {
        ret = UCS_ERR_UNREACHABLE;
        error("iface is unreachable.\n");
        goto err_ucx_destroy;
    }

    TRY(ucx_create_ep(ucx), ret, goto err_ucx_destroy);

    return UCS_OK;

err_ucx_destroy:
    ucx_destroy(ucx);
    return ret;
}

// send and recv ///////////////////////////////////////////////////////////////

/*
 * All the helper types and functions come from the uct_hello_world example.
 */

/* Helper data type for am_short */
typedef struct {
    uint64_t header;
    char    *payload;
    size_t   len;
} am_short_args_t;

/* Helper data type for am_bcopy */
typedef struct {
    char  *data;
    size_t len;
} am_bcopy_args_t;

/* Helper data type for am_zcopy */
typedef struct {
    uct_completion_t uct_comp;
    uct_md_h         md;
    uct_mem_h        memh;
} zcopy_comp_t;

/* Helper function for am_short */
void am_short_params_pack(char *buf, size_t len, am_short_args_t *args)
{
    args->header = *(uint64_t *)buf;
    if (len > sizeof(args->header)) {
        args->payload = (buf + sizeof(args->header));
        args->len = len - sizeof(args->header);
    } else {
        args->payload = NULL;
        args->len = 0;
    }
}

ucs_status_t do_am_short(ucx_t *ucx, ucx_buf_t buf, uint8_t id)
{
    ucs_status_t    status;
    am_short_args_t send_args;

    am_short_params_pack(buf.mem, buf.len, &send_args);

    do {
        /* Send active message to remote endpoint */
        status = uct_ep_am_short(ucx->ep.data, id, send_args.header,
                                 send_args.payload, send_args.len);
        uct_worker_progress(ucx->worker);
    } while (status == UCS_ERR_NO_RESOURCE);

    return status;
}

size_t am_bcopy_data_pack_cb(void *dest, void *arg)
{
    am_bcopy_args_t *bc_args = arg;
    // this program uses only host memory
    memcpy(dest, bc_args->data, bc_args->len);
    return bc_args->len;
}

ucs_status_t do_am_bcopy(ucx_t *ucx, ucx_buf_t buf, uint8_t id)
{
    am_bcopy_args_t args;
    ssize_t         len;

    args.data = buf.mem;
    args.len = buf.len;

    /* Send active message to remote endpoint */
    do {
        len = uct_ep_am_bcopy(ucx->ep.data, id, am_bcopy_data_pack_cb, &args,
                              0);
        uct_worker_progress(ucx->worker);
    } while (len == UCS_ERR_NO_RESOURCE);
    /* Negative len is an error code */
    return (len >= 0) ? UCS_OK : (ucs_status_t)len;
}

/* Completion callback for am_zcopy */
void zcopy_completion_cb(uct_completion_t *self)
{
    zcopy_comp_t *comp = (zcopy_comp_t *)self;
    assert((comp->uct_comp.count == 0) && (self->status == UCS_OK));
    if (comp->memh != UCT_MEM_HANDLE_NULL) {
        uct_md_mem_dereg(comp->md, comp->memh);
    }
    desc_holder = (void *)0xDEADBEEF;
}

ucs_status_t do_am_zcopy(ucx_t *ucx, ucx_buf_t buf, uint8_t id)
{
    ucs_status_t status = UCS_OK;
    uct_mem_h    memh;
    uct_iov_t    iov;
    zcopy_comp_t comp;

    if (ucx->md_attr.cap.flags & UCT_MD_FLAG_NEED_MEMH) {
        status = uct_md_mem_reg(ucx->md, buf.mem, buf.len,
                                UCT_MD_MEM_ACCESS_RMA, &memh);
    } else {
        memh = UCT_MEM_HANDLE_NULL;
    }

    iov.buffer = buf.mem;
    iov.length = buf.len;
    iov.memh = memh;
    iov.stride = 0;
    iov.count = 1;

    comp.uct_comp.func = zcopy_completion_cb;
    comp.uct_comp.count = 1;
    comp.uct_comp.status = UCS_OK;
    comp.md = ucx->md;
    comp.memh = memh;

    if (status == UCS_OK) {
        do {
            status = uct_ep_am_zcopy(ucx->ep.data, id, NULL, 0, &iov, 1, 0,
                                     (uct_completion_t *)&comp);
            uct_worker_progress(ucx->worker);
        } while (status == UCS_ERR_NO_RESOURCE);

        if (status == UCS_INPROGRESS) {
            while (!desc_holder) {
                /* Explicitly progress outstanding active message request */
                uct_worker_progress(ucx->worker);
            }
            status = UCS_OK;
        }
    }
    return status;
}

ucs_status_t ucx_send(ucx_t *ucx, ucx_buf_t buf)
{
    ucs_status_t ret = UCS_OK;
    uint8_t      id = 0;
    switch (ucx->am_type) {
    case UCT_IFACE_FLAG_AM_SHORT:
        TRY(do_am_short(ucx, buf, id), ret);
        break;
    case UCT_IFACE_FLAG_AM_BCOPY:
        TRY(do_am_bcopy(ucx, buf, id), ret);
        break;
    case UCT_IFACE_FLAG_AM_ZCOPY:
        TRY(do_am_zcopy(ucx, buf, id), ret);
        break;
    default:
        error("unknown am type: %d.\n", ucx->am_type);
    }

    return ret;
}

ucs_status_t ucx_recv(ucx_t *ucx, ucx_buf_t *buf)
{
    recv_desc_t *rdesc;

    while (desc_holder == NULL) {
        /* Explicitly progress any outstanding active message requests */
        uct_worker_progress(ucx->worker);
    }

    rdesc = desc_holder;
    desc_holder = NULL;

    if (rdesc->is_uct_desc) {
        /* Release descriptor because callback returns UCS_INPROGRESS */
        uct_iface_release_desc(rdesc);
    } else {
        *buf = rdesc->buf;
        free(rdesc);
    }
    return UCS_OK;
}

// oob barrier /////////////////////////////////////////////////////////////////

int barrier(ucx_t *ucx)
{
    struct pollfd pfd;
    int           dummy = 0;
    ssize_t       ret;
    oob_buf_t     buf = oob_buf_create_from_ptr(&dummy, sizeof(int));

    ret = oob_send(ucx->oob, buf);
    if (ret < 0) {
        return ret;
    }

    debug("barrier dummy sent.\n");

    pfd.fd = ucx->oob.sockfd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    do {
        ret = poll(&pfd, 1, 1);
        uct_worker_progress((uct_worker_h)ucx->worker);
    } while (ret != 1);

    ret = oob_recv(ucx->oob, &buf);

    debug("barrier dummy received.\n");

    return ret;
}
