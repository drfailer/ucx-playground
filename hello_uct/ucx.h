#ifndef UCX
#define UCX
#include "../oob/oob.h"
#include <stdint.h>
#include <ucp/api/ucp.h>
#include <ucp/api/ucp_def.h>
#include <uct/api/uct.h>
#define UCX_DEBUG

#define MAX_MD_RESSOURCES 10

typedef struct {
    void  *mem;
    size_t len;
} ucx_buf_t;


typedef struct {
    int is_uct_desc;
    ucx_buf_t buf;
} recv_desc_t;

typedef struct ucx_endpoint {
    ucs_status_t   status;
    uct_ep_addr_t *addr;
    uct_ep_h       data;
} ucx_endpoint_t;

typedef struct {
    ucs_async_context_t *async_context;
    uct_worker_h         worker; /* ressources of the communication thread */
    uct_iface_attr_t     iface_attr;
    uct_iface_h          iface; /* Communication interface context */
    uct_iface_addr_t    *iface_addr;
    uct_device_addr_t   *dev_addr;
    uct_md_attr_t        md_attr;
    uct_md_h             md;
    ucx_endpoint_t       ep;
    int                  am_type;
    struct {
        uct_iface_addr_t  *iface_addr;
        uct_device_addr_t *dev_addr;
        uct_ep_addr_t     *ep_addr;
    } peer;
    oob_t oob;
} ucx_t;

ucx_t        ucx_create(char const *server, uint16_t port, int am_type);
void         ucx_destroy(ucx_t *data);
ucs_status_t ucx_init(ucx_t *ucx, char const *dev_name, char const *tl_name,
                      ucs_memory_type_t mem_type);
int barrier(ucx_t *ucx);

ucs_status_t list_tl();

ucs_status_t ucx_send(ucx_t *ucx, ucx_buf_t buf);
ucs_status_t ucx_recv(ucx_t *ucx, ucx_buf_t *buf);

#endif
