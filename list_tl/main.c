/*
 * Test program that uses uct to list the components and transport layers.
 * A better listing can be achieved using the ucx_info tool.
 */

#include <assert.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <string.h>
#include <ucs/sys/compiler_def.h>
#include <uct/api/uct.h>
#define MAX_MD_RESSOURCES 10

#define error(...) fprintf(stderr, "[ERROR]: " __VA_ARGS__);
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

static ucs_status_t list_tl_in_md(uct_md_t *md)
{
    ucs_status_t            ret = 0;
    uct_tl_resource_desc_t *tl_resources;
    unsigned                nb_tl_resources;

    TRY(uct_md_query_tl_resources(md, &tl_resources, &nb_tl_resources), ret);
    printf("- tl ressources (%d):\n", nb_tl_resources);
    for (size_t i = 0; i < nb_tl_resources; ++i) {
        uct_tl_resource_desc_t tl = tl_resources[i];
        printf("  - tl: %s:%s.\n", tl.dev_name, tl.tl_name);
    }
    uct_release_tl_resource_list(tl_resources);
    return ret;
}

static ucs_status_t list_lt_in_component(uct_component_h      cmpt,
                                         uct_component_attr_t cmpt_attr)
{
    ucs_status_t  ret = UCS_OK;
    uct_md_t     *md;
    uct_md_attr_t md_attr;

    for (size_t i = 0; i < cmpt_attr.md_resource_count; ++i) {
        TRY(md_init(cmpt, cmpt_attr.md_resources[i].md_name, &md, &md_attr),
            ret);
        list_tl_in_md(md);
        uct_md_close(md);
        md = NULL;
    }
    return ret;
}

ucs_status_t list_tl()
{
    uct_component_h     *cmpt;
    uct_component_attr_t cmpt_attr;
    unsigned             nb_components;
    ucs_status_t         ret;
    // Note: if this is not large enough, the program will crash
    uct_md_resource_desc_t buf[MAX_MD_RESSOURCES];

    TRY(uct_query_components(&cmpt, &nb_components), ret);
    for (size_t i = 0; i < nb_components; ++i) {
        // get memory domain ressources
        cmpt_attr.field_mask = UCT_COMPONENT_ATTR_FIELD_MD_RESOURCE_COUNT
                               | UCT_COMPONENT_ATTR_FIELD_MD_RESOURCES
                               | UCT_COMPONENT_ATTR_FIELD_NAME;
        cmpt_attr.md_resources = buf;
        TRY(uct_component_query(cmpt[i], &cmpt_attr), ret,
            goto free_component_list);
        assert(cmpt_attr.md_resource_count < MAX_MD_RESSOURCES);
        printf("component: %s (%d ressources)\n", cmpt_attr.name,
               cmpt_attr.md_resource_count);
        TRY(list_lt_in_component(cmpt[i], cmpt_attr), ret,
            goto free_component_list);
    }

free_component_list:
    uct_release_component_list(cmpt);
    return ret;
}

int main(void) {
    return list_tl();
}
