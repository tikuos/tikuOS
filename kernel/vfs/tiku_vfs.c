/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_vfs.c - tree walker, path resolver, read/write dispatch, watch.
 *
 * Resolves paths against static nodes and bounded boot-time mounts, then calls
 * their handlers -- no heap allocation or inodes.  Also owns the watch table
 * and the change ring, fed on every successful write and by tiku_vfs_notify().
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* INCLUDES                                                                  */
/*---------------------------------------------------------------------------*/

#include "tiku_vfs.h"
#include "tiku_vfs_cache.h"
#include <kernel/process/tiku_process.h>
#include <hal/tiku_cpu.h>
#include <limits.h>   /* INT_MAX */
#include <stdio.h>
#include <string.h>   /* memcpy, memmove, memset, strcmp, strlen */

/*---------------------------------------------------------------------------*/
/* PRIVATE STATE                                                             */
/*---------------------------------------------------------------------------*/

static const tiku_vfs_node_t *vfs_root;

/** Node whose handler is running; tiku_vfs_serving() reports it. */
static const tiku_vfs_node_t *vfs_serving;

/** One boot-time mount: a subtree attached under a static directory. */
typedef struct {
    const tiku_vfs_node_t *parent;   /**< directory the subtree sits in */
    const tiku_vfs_node_t *node;     /**< root of the mounted subtree   */
} vfs_mount_t;

static vfs_mount_t mounts[TIKU_VFS_MOUNT_MAX];
static unsigned    mount_count;

/** Deepest subtree tiku_vfs_mount() walks, in levels below its root. */
#define VFS_MOUNT_DEPTH_MAX 12u

/**
 * @brief Return a directory's child by index, mounts after static children.
 *
 * Resolve, list, reverse lookup, the manifest and the statistics all walk
 * through this, so they see the same namespace.
 *
 * @param dir    Directory to index (a file has no children)
 * @param index  Child index: static children first, then mounts in order
 * @return The child, or NULL past the last one
 */
static const tiku_vfs_node_t *vfs_child(const tiku_vfs_node_t *dir,
                                        unsigned index)
{
    unsigned i;

    if (dir->type != TIKU_VFS_DIR) {
        return NULL;
    }
    if (index < dir->child_count && dir->children != NULL) {
        return &dir->children[index];
    }
    index -= dir->child_count;
    for (i = 0; i < mount_count; i++) {
        if (mounts[i].parent == dir && index-- == 0u) {
            return mounts[i].node;
        }
    }
    return NULL;
}

const tiku_vfs_node_t *tiku_vfs_child_at(const tiku_vfs_node_t *directory,
                                      unsigned index)
{
    return directory == NULL ? NULL : vfs_child(directory, index);
}

/**
 * @brief One watch subscription: each notify of @ref node posts
 *        TIKU_EVENT_VFS to @ref proc.
 *
 * A slot is free when @ref node is NULL.  Slots live in SRAM, so a
 * subscription lasts one boot and its owner subscribes again at init.
 */
typedef struct {
    const tiku_vfs_node_t *node;   /**< watched node (NULL = free) */
    struct tiku_process   *proc;   /**< event receiver             */
} tiku_vfs_watch_slot_t;

/*
 * The watch table.  Fixed capacity (TIKU_VFS_WATCH_MAX, default 8), linear
 * scans.  Mutation runs in process context inside tiku_atomic_enter()/exit()
 * so an ISR scan in tiku_vfs_notify() sees a fully-valid or a free slot,
 * never a torn one; the scans themselves take no lock because processes are
 * cooperative and do not preempt each other.
 */
static tiku_vfs_watch_slot_t watch_table[TIKU_VFS_WATCH_MAX];

/*---------------------------------------------------------------------------*/
/* PRIVATE HELPERS                                                           */
/*---------------------------------------------------------------------------*/

/**
 * @brief Compare a path component against a node name
 *
 * Matches the characters in [comp, comp+len) against name.
 * Returns 1 if equal, 0 otherwise.
 */
static int comp_match(const char *comp, size_t len, const char *name)
{
    size_t i;

    for (i = 0; i < len; i++) {
        if (name[i] == '\0' || name[i] != comp[i]) {
            return 0;
        }
    }

    return name[len] == '\0';
}

/*---------------------------------------------------------------------------*/
/* PUBLIC FUNCTIONS                                                          */
/*---------------------------------------------------------------------------*/

void tiku_vfs_init(const tiku_vfs_node_t *root)
{
    vfs_root = root;
    mount_count = 0;
}

/*---------------------------------------------------------------------------*/

const tiku_vfs_node_t *tiku_vfs_resolve(const char *path)
{
    const tiku_vfs_node_t *node;
    const char *p;
    const char *comp;
    size_t comp_len;
    unsigned i;
    const tiku_vfs_node_t *child;
    int found;

    if (path == NULL || path[0] != '/' || vfs_root == NULL) {
        return NULL;
    }

    node = vfs_root;
    p = path;      /* next_segment skips the leading '/' itself */

    /* One segment per iteration; "/" alone yields none -> root. */
    while (tiku_vfs_next_segment(&p, &comp, &comp_len)) {

        if (node->type != TIKU_VFS_DIR) {
            return NULL;
        }

        found = 0;
        for (i = 0; (child = vfs_child(node, i)) != NULL; i++) {
            if (comp_match(comp, comp_len, child->name)) {
                node = child;
                found = 1;
                break;
            }
        }

        if (!found) {
            return NULL;
        }
    }

    return node;
}

/**
 * @brief Check a subtree before it is mounted.
 *
 * Rejects malformed names and child tables, excess depth and long paths.
 * With attached set, also rejects nodes already in the namespace.
 * The depth bound ends cycles within the subtree.
 *
 * @param node     Subtree root to check
 * @param depth    Levels below the mounted root
 * @param pathlen  Length of the parent's path
 * @param attached Also check whether nodes are already published
 * @return 1 if the subtree may be mounted, 0 otherwise
 */
static int mount_valid(const tiku_vfs_node_t *node, unsigned depth,
                       size_t pathlen, int attached)
{
    unsigned i;
    unsigned j;
    char existing[2];
    const char *p;

    if (node == NULL || node->name == NULL || node->name[0] == '\0' ||
        depth > VFS_MOUNT_DEPTH_MAX) {
        return 0;
    }
    for (p = node->name; *p != '\0'; p++) {
        if ((unsigned char)*p <= 32u || *p == '/' ||
            (unsigned char)*p == 127u) {
            return 0;
        }
    }
    if (strcmp(node->name, ".") == 0 || strcmp(node->name, "..") == 0 ||
        pathlen + 1u + strlen(node->name) >= TIKU_VFS_PATH_MAX ||
        (attached && tiku_vfs_path_of(node, existing, sizeof existing) >= 0)) {
        return 0;
    }
    if (node->type == TIKU_VFS_FILE) {
        return node->child_count == 0u && node->dyn == NULL;
    }
    if (node->type != TIKU_VFS_DIR ||
        (node->child_count != 0u && node->children == NULL)) {
        return 0;
    }
    for (i = 0; i < node->child_count; i++) {
        const tiku_vfs_node_t *c = &node->children[i];

        if (!mount_valid(c, depth + 1u,
                         pathlen + 1u + strlen(node->name), attached)) {
            return 0;
        }
        for (j = 0; j < i; j++) {
            if (strcmp(c->name, node->children[j].name) == 0) {
                return 0;
            }
        }
    }
    return 1;
}

int tiku_vfs_validate_node(const tiku_vfs_node_t *node, size_t parent_len)
{
    return parent_len < TIKU_VFS_PATH_MAX &&
        mount_valid(node, 0u, parent_len, 0)
        ? TIKU_VFS_OK : TIKU_VFS_EINVAL;
}

int tiku_vfs_mount(const char *parent, const tiku_vfs_node_t *node)
{
    const tiku_vfs_node_t *dir = tiku_vfs_resolve(parent);
    const tiku_vfs_node_t *c;
    unsigned i;
    char path[2];
    int len;

    if (dir == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (dir->type != TIKU_VFS_DIR || dir->dyn != NULL) {
        return TIKU_VFS_EACCES;
    }
    len = tiku_vfs_path_of(dir, path, sizeof path);
    if (len < 0 ||
        !mount_valid(node, 0u, (dir == vfs_root) ? 0u : (size_t)len, 1)) {
        return TIKU_VFS_EINVAL;
    }
    for (i = 0; (c = vfs_child(dir, i)) != NULL; i++) {
        if (strcmp(c->name, node->name) == 0) {
            return TIKU_VFS_ECONFLICT;
        }
    }
    if (mount_count >= TIKU_VFS_MOUNT_MAX) {
        return TIKU_VFS_E2BIG;
    }
    mounts[mount_count].parent = dir;
    mounts[mount_count].node = node;
    mount_count++;
    return TIKU_VFS_OK;
}

/*---------------------------------------------------------------------------*/
/* DYNAMIC DIRECTORY SUPPORT                                                 */
/*---------------------------------------------------------------------------*/

/**
 * @brief Find the deepest dynamic-directory ancestor of @p path.
 *
 * Everything after that ancestor's slash, slashes included, is the child
 * name: the store keeps one flat name and the shell shows its slashes as
 * sub-folders, so /data/logs/jan.txt is child "logs/jan.txt" of /data.
 *
 * @param path      Absolute path
 * @param name_out  Receives the child name, a pointer into @p path
 * @return The dynamic directory, or NULL when no ancestor is one
 */
static const tiku_vfs_node_t *vfs_parent_of(const char *path,
                                            const char **name_out)
{
    const char *p, *end;
    char pbuf[TIKU_VFS_PATHBUF];
    size_t plen;
    const tiku_vfs_node_t *par;

    if (path == NULL || path[0] != '/') {
        return NULL;
    }
    for (end = path; *end != '\0'; end++) {
        ;                                      /* find the terminator */
    }
    /* Walk back over each '/': the first (deepest) whose prefix resolves to a
     * dynamic dir wins.  The leading slash is never examined, so the root
     * cannot be the dynamic directory. */
    for (p = end; p > path; p--) {
        if (*p != '/' || p[1] == '\0') {       /* not a separating slash */
            continue;
        }
        plen = (size_t)(p - path);
        if (plen == 0) {
            par = vfs_root;
        } else if (plen < sizeof pbuf) {
            memcpy(pbuf, path, plen);
            pbuf[plen] = '\0';
            par = tiku_vfs_resolve(pbuf);
        } else {
            continue;                          /* prefix too long for scratch */
        }
        if (par != NULL && par->dyn != NULL) {
            *name_out = p + 1;
            return par;
        }
    }
    return NULL;
}

/**
 * @brief A dynamic child's name without its trailing slashes.
 *
 * vfs_parent_of() keeps them: a folder's marker is a name that ends in one.
 *
 * @param name  The child name, as vfs_parent_of() gives it
 * @param pbuf  TIKU_VFS_PATHBUF bytes, used when there is a slash to drop
 * @return @p name itself or @p pbuf, or NULL when the name does not fit
 *         @p pbuf
 */
static const char *vfs_dir_name(const char *name, char *pbuf)
{
    size_t len = strlen(name);
    size_t kept = len;

    while (kept > 0u && name[kept - 1u] == '/') {
        kept--;
    }
    if (kept == len) {
        return name;
    }
    if (kept >= TIKU_VFS_PATHBUF) {
        return NULL;
    }
    memcpy(pbuf, name, kept);
    pbuf[kept] = '\0';
    return pbuf;
}

/**
 * @brief Read a dynamic child through its directory's dyn ops.
 * @return The read op's result, or TIKU_VFS_ENOENT when no dynamic directory
 *         holds @p path
 */
static int vfs_dyn_read(const char *path, char *buf, size_t max)
{
    const char *name = NULL;
    const tiku_vfs_node_t *par = vfs_parent_of(path, &name);
    if (par == NULL || par->dyn == NULL || par->dyn->read == NULL) {
        return TIKU_VFS_ENOENT;
    }
    return par->dyn->read(name, buf, max);
}

/**
 * @brief Write or create a dynamic child through its directory's dyn ops.
 *
 * On success the directory is notified: the change ring records a CHANGED
 * event for it and its watchers receive TIKU_EVENT_VFS.
 *
 * @return The write op's result, or TIKU_VFS_ENOENT when no dynamic directory
 *         holds @p path
 */
static int vfs_dyn_write(const char *path, const char *data, size_t len)
{
    const char *name = NULL;
    const tiku_vfs_node_t *par = vfs_parent_of(path, &name);
    int rc;
    if (par != NULL && par->dyn != NULL && par->dyn->read_only) {
        return TIKU_VFS_EACCES;
    }
    if (par == NULL || par->dyn == NULL || par->dyn->write == NULL) {
        return TIKU_VFS_ENOENT;
    }
    rc = par->dyn->write(name, data, len);
    if (rc == 0) {
        tiku_vfs_notify(par);   /* the change ring records the directory */
    }
    return rc;
}

/**
 * @brief Delete a dynamic child; on success notify its directory.
 * @return The unlink op's result, or -1 when no dynamic directory holds it
 */
static int vfs_dyn_unlink(const char *path)
{
    const char *name = NULL;
    const tiku_vfs_node_t *par = vfs_parent_of(path, &name);
    int rc;
    if (par != NULL && par->dyn != NULL && par->dyn->read_only) {
        return TIKU_VFS_EACCES;
    }
    if (par == NULL || par->dyn == NULL || par->dyn->unlink == NULL) {
        return -1;
    }
    rc = par->dyn->unlink(name);
    if (rc == 0) {
        tiku_vfs_notify(par);   /* the change ring records the directory */
    }
    return rc;
}

/**
 * @brief Read handler of a listed dynamic file; returns -1.
 *
 * A dynamic child is read and written through its directory's dyn ops.  This
 * pair marks the listed node readable and, for writable stores, writable;
 * tiku_vfs_resolve() never returns such a node.
 */
static int vfs_dyn_file_rd(char *b, size_t m)        { (void)b; (void)m; return -1; }
/** @brief Write handler of a listed dynamic file; returns -1. */
static int vfs_dyn_file_wr(const char *b, size_t l)  { (void)b; (void)l; return -1; }

/** @brief The list callback and context vfs_dyn_list_thunk() forwards to. */
typedef struct { tiku_vfs_list_fn cb; void *ctx; uint8_t read_only; } vfs_dyn_list_adapter_t;
/**
 * @brief Adapt a dynamic-directory entry to the tiku_vfs_list_fn callback.
 *
 * Synthesises a node valid only for the duration of the callback: a name
 * ending in '/' becomes a DIR with the slash stripped (`ls` re-appends it),
 * anything else a FILE whose write flag follows the directory's read_only field.
 *
 * @param name  Entry name from the parent's dyn list op
 * @param vad   The vfs_dyn_list_adapter_t carrying the real callback + ctx
 */
static void vfs_dyn_list_thunk(const char *name, void *vad)
{
    vfs_dyn_list_adapter_t *ad = (vfs_dyn_list_adapter_t *)vad;
    tiku_vfs_node_t tmp;
    size_t len = (name != NULL) ? strlen(name) : 0;
    memset(&tmp, 0, sizeof tmp);
    if (len > 0 && name[len - 1] == '/') {
        char dbuf[64];                 /* name without the trailing slash */
        if (len - 1 < sizeof dbuf) {
            memcpy(dbuf, name, len - 1);
            dbuf[len - 1] = '\0';
            tmp.name = dbuf;
        } else {
            tmp.name = name;
        }
        tmp.type = TIKU_VFS_DIR;       /* `ls` re-appends the '/' */
        ad->cb(&tmp, ad->ctx);
    } else {
        tmp.name  = name;
        tmp.type  = TIKU_VFS_FILE;
        tmp.read  = vfs_dyn_file_rd;
        tmp.write = ad->read_only ? NULL : vfs_dyn_file_wr;
        ad->cb(&tmp, ad->ctx);
    }
}

static uint8_t vfs_cap_permitted(tiku_vfs_cap_t req);

int tiku_vfs_unlink(const char *path)
{
    if (!vfs_cap_permitted(TIKU_VFS_CAP_FS)) {
        return TIKU_VFS_EPERM;
    }
    return vfs_dyn_unlink(path);
}

/*---------------------------------------------------------------------------*/

/**
 * @brief Run a readable file's handler, or answer from the read cache.
 *
 * @param node  Node to read; NULL yields TIKU_VFS_ENOENT
 * @param buf   Output buffer
 * @param max   Buffer capacity
 * @return Bytes rendered (snprintf-style), TIKU_VFS_EACCES for a node that
 *         is not a readable file, or the handler's negative status
 */
static int vfs_read_dispatch(const tiku_vfs_node_t *node, char *buf,
                             size_t max)
{
    if (node == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (node->type != TIKU_VFS_FILE || node->read == NULL) {
        return TIKU_VFS_EACCES;   /* exists, but not a readable file */
    }

#if TIKU_VFS_CACHE_ENABLE
    /* Nodes with a freshness window and a read without side effects go
     * through the read-coalescing cache: a fresh hit skips the handler; a
     * miss runs the handler and stores the rendering. */
    if (node->desc != NULL && node->desc->fresh_ticks > 0u &&
        (node->desc->flags & (TIKU_VFS_DF_READ_EFFECT |
                              TIKU_VFS_DF_READ_CONSUMES)) == 0u) {
        int hit = tiku_vfs_cache_get(node, buf, max);
        if (hit >= 0) {
            return hit;
        }
        return tiku_vfs_cache_sample(node, buf, max);
    }
#endif

    return node->read(buf, max);
}

/**
 * @brief Run a node's read with tiku_vfs_serving() reporting the node.
 * @return The full length the handler or the cache reported, or a negative
 *         status
 */
static int vfs_read_node_full(const tiku_vfs_node_t *node, char *buf,
                              size_t max)
{
    const tiku_vfs_node_t *outer = vfs_serving;
    int rc;

    vfs_serving = node;
    rc = vfs_read_dispatch(node, buf, max);
    vfs_serving = outer;          /* a handler may itself read a node */
    return rc;
}

/**
 * @brief The characters a text read left in a buffer of @p max bytes.
 *
 * A handler returns its full length, snprintf-style; text that did not fit
 * holds max - 1 characters and a NUL.
 */
static int vfs_text_kept(int rc, size_t max)
{
    if (rc >= 0 && (size_t)rc >= max) {
        return (max > 0u) ? (int)(max - 1u) : 0;
    }
    return rc;
}

int tiku_vfs_read_node(const tiku_vfs_node_t *node, char *buf, size_t max)
{
    return vfs_text_kept(vfs_read_node_full(node, buf, max), max);
}

const tiku_vfs_node_t *tiku_vfs_serving(void)
{
    return vfs_serving;
}

/**
 * @brief Read @p path, cut to @p max; @p total receives the full length.
 *
 * A static node's text is cut as tiku_vfs_read_node() cuts it.  A dynamic
 * directory's store copies at most @p max bytes and returns its full length.
 */
static int vfs_read_path(const char *path, char *buf, size_t max,
                         size_t *total)
{
    const tiku_vfs_node_t *node = tiku_vfs_resolve(path);
    int rc;

    if (node != NULL) {
        rc = vfs_read_node_full(node, buf, max);     /* static node */
        *total = (rc > 0) ? (size_t)rc : 0u;
        return vfs_text_kept(rc, max);
    }
    rc = vfs_dyn_read(path, buf, max);               /* dynamic /data/<file> */
    *total = (rc > 0) ? (size_t)rc : 0u;
    return (rc > 0 && (size_t)rc > max) ? (int)max : rc;
}

int tiku_vfs_read(const char *path, char *buf, size_t max)
{
    size_t total;

    return vfs_read_path(path, buf, max, &total);
}

int tiku_vfs_read_total(const char *path, char *buf, size_t max,
                        size_t *total)
{
    size_t full;
    int rc = vfs_read_path(path, buf, max, &full);

    if (total != NULL) {
        *total = full;
    }
    return rc;
}

/*---------------------------------------------------------------------------*/
/* STREAMED READ                                                             */
/*---------------------------------------------------------------------------*/

/**
 * @brief Serve @p offset on from a content of @p len bytes rendered into
 *        @p buf, of which the first @p kept bytes are there.
 * @return The bytes moved to the start of @p buf, 0 at or past the end, or
 *         TIKU_VFS_ENOTSUP for an offset past 0 into a content cut short
 */
static int vfs_slice(char *buf, size_t kept, uint32_t len, uint32_t offset)
{
    if (offset == 0u) {
        return (int)kept;
    }
    if ((uint32_t)kept < len) {
        return TIKU_VFS_ENOTSUP;
    }
    if (offset >= len) {
        return 0;
    }
    memmove(buf, buf + offset, (size_t)(len - offset));
    return (int)(len - offset);
}

/**
 * @brief Keep a producer's count within @p max and set @p total.
 * @return @p rc, cut to @p max
 */
static int vfs_read_at_done(int rc, size_t max, uint32_t full,
                            uint32_t *total)
{
    if (rc > 0 && (size_t)rc > max) {
        rc = (int)max;
    }
    if (total != NULL) {
        *total = (rc < 0) ? 0u : full;
    }
    return rc;
}

int tiku_vfs_read_at_node(const tiku_vfs_node_t *node, uint32_t offset,
                          char *buf, size_t max, uint32_t *total)
{
    const tiku_vfs_desc_t *d;
    const tiku_vfs_node_t *outer = vfs_serving;
    uint32_t full = 0u;
    int rc;

    if (total != NULL) {
        *total = 0u;
    }
    if (node == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (buf == NULL || max == 0u) {
        return TIKU_VFS_EINVAL;
    }
    if (node->type != TIKU_VFS_FILE || node->read == NULL) {
        return TIKU_VFS_EACCES;
    }
    if (max > (size_t)INT_MAX) {
        max = (size_t)INT_MAX;
    }
    d = node->desc;
    vfs_serving = node;
    if (d != NULL && d->read_at != NULL) {
        rc = d->read_at(offset, buf, max, &full);
    } else if (offset > 0u && d != NULL &&
               (d->flags & (TIKU_VFS_DF_READ_EFFECT |
                            TIKU_VFS_DF_READ_CONSUMES)) != 0u) {
        rc = TIKU_VFS_ENOTSUP;     /* a second render repeats the effect */
    } else {
        rc = node->read(buf, max);
        if (rc >= 0) {
            full = (uint32_t)rc;
            rc = vfs_slice(buf, ((size_t)rc < max) ? (size_t)rc : max - 1u,
                           full, offset);
        }
    }
    vfs_serving = outer;
    return vfs_read_at_done(rc, max, full, total);
}

int tiku_vfs_read_at(const char *path, uint32_t offset, char *buf,
                     size_t max, uint32_t *total)
{
    const tiku_vfs_node_t *node = tiku_vfs_resolve(path);
    const tiku_vfs_node_t *par;
    const char *name = NULL;
    uint32_t full = 0u;
    int rc;

    if (node != NULL) {
        return tiku_vfs_read_at_node(node, offset, buf, max, total);
    }
    if (total != NULL) {
        *total = 0u;
    }
    par = vfs_parent_of(path, &name);
    if (par == NULL || par->dyn == NULL ||
        (par->dyn->read == NULL && par->dyn->read_at == NULL)) {
        return TIKU_VFS_ENOENT;
    }
    if (buf == NULL || max == 0u) {
        return TIKU_VFS_EINVAL;
    }
    if (max > (size_t)INT_MAX) {
        max = (size_t)INT_MAX;
    }
    if (par->dyn->read_at != NULL) {
        rc = par->dyn->read_at(name, offset, buf, max, &full);
    } else {
        rc = par->dyn->read(name, buf, max);    /* copies at most max bytes */
        if (rc >= 0) {
            full = (uint32_t)rc;
            rc = vfs_slice(buf, ((size_t)rc < max) ? (size_t)rc : max,
                           full, offset);
        }
    }
    return vfs_read_at_done(rc, max, full, total);
}

const char *tiku_vfs_read_policy(const tiku_vfs_node_t *node)
{
    const tiku_vfs_desc_t *d = (node != NULL) ? node->desc : NULL;

    if (node == NULL || node->type != TIKU_VFS_FILE || node->read == NULL) {
        return "none";
    }
    if (d == NULL) {
        return "unknown";
    }
    if (d->flags & TIKU_VFS_DF_READ_CONSUMES) {
        return "consume";
    }
    if (d->flags & TIKU_VFS_DF_READ_EFFECT) {
        return "effect";
    }
    if (d->fresh > TIKU_VFS_FRESH_LIVE) {
        return "unknown";
    }
    if (d->fresh == TIKU_VFS_FRESH_LIVE || d->ecost >= TIKU_VFS_E_PERIPH) {
        return "sample";
    }
    return "poll";
}

int tiku_vfs_read_passive(const char *path, char *buf, size_t max)
{
    const tiku_vfs_node_t *node = tiku_vfs_resolve(path);

    if (node == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (buf == NULL || max == 0u) {
        return TIKU_VFS_EINVAL;
    }
    if (strcmp(tiku_vfs_read_policy(node), "poll") != 0 ||
        (node->desc->flags & TIKU_VFS_DF_SECRET) != 0u) {
        return TIKU_VFS_EACCES;
    }
    return tiku_vfs_read_node(node, buf, max);
}

/*---------------------------------------------------------------------------*/
/* TYPED ACCESS                                                              */
/*---------------------------------------------------------------------------*/
/*
 * A typed read calls the descriptor's native producer, or renders the text
 * handler once and decodes the leading number.  The decoder calls no libc
 * parser, so it parses the same under every libc and locale.
 */

/* Short tokens for tiku_vfs_desc_str(); indexed by the matching enum. */
static const char *const vfs_vtype_names[] = {
    "none", "u32", "i32", "bool", "fixed", "str"
};
static const char *const vfs_unit_names[] = {
    "", "bool", "count", "bytes", "s", "ms", "ticks", "Hz",
    "mV", "mA", "C", "mC", "%", "adc", "uJ"
};
static const char *const vfs_fresh_names[] = { "static", "cached", "live" };
static const char *const vfs_ecost_names[] = { "free", "cheap", "periph", "bus" };

#define VFS_NAME_OF(tbl, i)                                                 \
    (((unsigned)(i) < (sizeof(tbl) / sizeof((tbl)[0]))) ? (tbl)[(i)] : "?")

/**
 * @brief Parse a leading integer (optional sign, decimal or 0x hex).
 *
 * Skips leading blanks, reads one signed/unsigned integer, and stops
 * at the first non-digit (e.g. the trailing '\n', or "err").
 *
 * @return 0 and sets the magnitude and sign on success; -1 if no
 *         digits were seen.
 */
static int vfs_parse_num(const char *s, uint32_t *mag, int *neg)
{
    uint32_t acc = 0;
    int any = 0;

    *neg = 0;
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s == '-') {
        *neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        for (;;) {
            char c = *s;
            int d;
            if (c >= '0' && c <= '9') {
                d = c - '0';
            } else if (c >= 'a' && c <= 'f') {
                d = c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                d = c - 'A' + 10;
            } else {
                break;
            }
            acc = acc * 16u + (uint32_t)d;
            any = 1;
            s++;
        }
    } else {
        while (*s >= '0' && *s <= '9') {
            acc = acc * 10u + (uint32_t)(*s - '0');
            any = 1;
            s++;
        }
    }

    if (!any) {
        return -1;
    }
    *mag = acc;
    return 0;
}

/** @brief Decode rendered text into @p out per the descriptor's type. */
static int vfs_decode_text(const char *s, const tiku_vfs_desc_t *d,
                           tiku_vfs_val_t *out)
{
    uint32_t mag;
    int neg;

    switch (d->vtype) {
    case TIKU_VFS_T_U32:
        if (vfs_parse_num(s, &mag, &neg) != 0) {
            return -1;
        }
        out->vtype = d->vtype;
        out->as.u = mag;
        return 0;

    case TIKU_VFS_T_I32:
    case TIKU_VFS_T_FIXED:
        if (vfs_parse_num(s, &mag, &neg) != 0) {
            return -1;
        }
        out->vtype = d->vtype;
        out->as.i = neg ? -(int32_t)mag : (int32_t)mag;
        return 0;

    case TIKU_VFS_T_BOOL:
        if (vfs_parse_num(s, &mag, &neg) == 0) {
            out->vtype = TIKU_VFS_T_BOOL;
            out->as.u = (mag != 0u) ? 1u : 0u;
            return 0;
        }
        /* Accept on/off, true/false as well as 0/1. */
        if (*s == 'o' || *s == 'O') {
            out->vtype = TIKU_VFS_T_BOOL;
            out->as.u = (s[1] == 'n' || s[1] == 'N') ? 1u : 0u;
            return 0;
        }
        if (*s == 't' || *s == 'T') {
            out->vtype = TIKU_VFS_T_BOOL;
            out->as.u = 1u;
            return 0;
        }
        if (*s == 'f' || *s == 'F') {
            out->vtype = TIKU_VFS_T_BOOL;
            out->as.u = 0u;
            return 0;
        }
        return -1;

    default:
        return -1;   /* STR / NONE: caller uses the text path */
    }
}

int tiku_vfs_read_val_node(const tiku_vfs_node_t *node, tiku_vfs_val_t *out)
{
    const tiku_vfs_desc_t *d;
    char tmp[24];
    int n;

    if (out == NULL) {
        return TIKU_VFS_EINVAL;
    }
    out->vtype = TIKU_VFS_T_NONE;
    out->unit = TIKU_VFS_U_NONE;
    out->scale = 0;
    out->as.u = 0;

    if (node == NULL) {
        return TIKU_VFS_ENOENT;
    }
    if (node->type != TIKU_VFS_FILE) {
        return TIKU_VFS_EACCES;
    }
    if (node->desc == NULL) {
        return TIKU_VFS_ERR;         /* readable, but carries no typed view */
    }
    d = node->desc;
    out->unit = d->unit;
    out->scale = d->scale;

    if (d->read_val != NULL) {
        return d->read_val(out);
    }
    if (node->read == NULL) {
        return TIKU_VFS_EACCES;
    }

    /* Render via the by-node read path so a typed read shares the
     * freshness cache (and decodes the cached text on a hit). */
    n = tiku_vfs_read_node(node, tmp, sizeof(tmp));
    if (n <= 0) {
        return (n < 0) ? n : TIKU_VFS_ERR;   /* an empty rendering: ERR */
    }
    tmp[n] = '\0';                /* a read keeps at most sizeof(tmp) - 1 */

    return vfs_decode_text(tmp, d, out);
}

int tiku_vfs_read_val(const char *path, tiku_vfs_val_t *out)
{
    return tiku_vfs_read_val_node(tiku_vfs_resolve(path), out);
}

int tiku_vfs_val_from_text(const tiku_vfs_node_t *node, const char *text,
                           tiku_vfs_val_t *out)
{
    if (out == NULL || text == NULL) {
        return TIKU_VFS_EINVAL;
    }
    out->vtype = TIKU_VFS_T_NONE;
    out->unit = TIKU_VFS_U_NONE;
    out->scale = 0;
    out->as.u = 0;
    if (node == NULL || node->desc == NULL) {
        return TIKU_VFS_ERR;
    }
    out->unit = node->desc->unit;
    out->scale = node->desc->scale;
    return vfs_decode_text(text, node->desc, out);
}

const char *tiku_vfs_unit_name(unsigned unit)
{
    return VFS_NAME_OF(vfs_unit_names, unit);
}

const tiku_vfs_desc_t *tiku_vfs_desc_of(const tiku_vfs_node_t *node)
{
    return (node != NULL) ? node->desc : NULL;
}

int tiku_vfs_desc_str(const tiku_vfs_node_t *node, char *buf, size_t max)
{
    const tiku_vfs_desc_t *d;
    int n;

    if (node == NULL || buf == NULL || max == 0) {
        return -1;
    }
    d = node->desc;
    if (d == NULL) {
        return snprintf(buf, max, "untyped\n");
    }

    n = snprintf(buf, max, "%s %s cost=%s fresh=%s read=%s",
                 VFS_NAME_OF(vfs_vtype_names, d->vtype),
                 VFS_NAME_OF(vfs_unit_names, d->unit),
                 VFS_NAME_OF(vfs_ecost_names, d->ecost),
                 VFS_NAME_OF(vfs_fresh_names, d->fresh),
                 tiku_vfs_read_policy(node));
    if (n < 0) {
        return -1;
    }
    if ((d->flags & TIKU_VFS_DF_RANGE) && (size_t)n < max) {
        int m = snprintf(buf + n, max - (size_t)n, " [%ld..%ld]",
                         (long)d->vmin, (long)d->vmax);
        if (m > 0) {
            n += m;
        }
    }
    if ((size_t)n < max) {
        int m = snprintf(buf + n, max - (size_t)n, "\n");
        if (m > 0) {
            n += m;
        }
    }
    return n;
}

const char *tiku_vfs_strerror(int status)
{
    switch (status) {
    case TIKU_VFS_OK:     return "OK";
    case TIKU_VFS_ERR:    return "ERR";
    case TIKU_VFS_ENOENT: return "ENOENT";
    case TIKU_VFS_EACCES: return "EACCES";
    case TIKU_VFS_EINVAL: return "EINVAL";
    case TIKU_VFS_ERANGE: return "ERANGE";
    case TIKU_VFS_E2BIG:  return "E2BIG";
    case TIKU_VFS_EIO:    return "EIO";
    case TIKU_VFS_EPERM:  return "EPERM";
    case TIKU_VFS_ECONFLICT: return "ECONFLICT";
    case TIKU_VFS_ESTALE: return "ESTALE";
    case TIKU_VFS_EBUSY: return "EBUSY";
    case TIKU_VFS_ENOTSUP: return "ENOTSUP";
    case TIKU_VFS_ECORRUPT: return "ECORRUPT";
    default:              return "E?";
    }
}

/*---------------------------------------------------------------------------*/
/* CALLER CAPABILITY                                                         */
/*---------------------------------------------------------------------------*/

/* Ambient capability of the channel driving the VFS: TIKU_VFS_CAP_ALL until
 * tiku_shell_io_set_backend() installs a backend with a narrower one. */
static tiku_vfs_cap_t vfs_caller_cap = TIKU_VFS_CAP_ALL;

tiku_vfs_cap_t tiku_vfs_caller_cap_set(tiku_vfs_cap_t cap)
{
    tiku_vfs_cap_t prev = vfs_caller_cap;
    vfs_caller_cap = cap;
    return prev;
}

tiku_vfs_cap_t tiku_vfs_caller_cap_get(void)
{
    return vfs_caller_cap;
}

/** @brief True iff the caller holds every capability bit @p req demands. */
static uint8_t vfs_cap_permitted(tiku_vfs_cap_t req)
{
    return (uint8_t)((req & (tiku_vfs_cap_t)~vfs_caller_cap) == 0u);
}

/*---------------------------------------------------------------------------*/

int tiku_vfs_write(const char *path, const char *data, size_t len)
{
    const tiku_vfs_node_t *node;
    const tiku_vfs_node_t *outer;
    int rc;

    if (data == NULL) {
        if (len != 0) {
            return TIKU_VFS_EINVAL;
        }
        data = "";   /* a zero-length write never hands a handler NULL */
    }
    node = tiku_vfs_resolve(path);
    if (node == NULL) {
        /* Dynamic child (create-on-write): mutating the file store needs FS. */
        if (!vfs_cap_permitted(TIKU_VFS_CAP_FS)) {
            return TIKU_VFS_EPERM;
        }
        return vfs_dyn_write(path, data, len);
    }
    if (node->type != TIKU_VFS_FILE || node->write == NULL) {
        return TIKU_VFS_EACCES;                  /* exists, but not writable */
    }
    if (!vfs_cap_permitted(node->req_cap)) {
        return TIKU_VFS_EPERM;                   /* caller lacks the cap */
    }

    outer = vfs_serving;
    vfs_serving = node;
    rc = node->write(data, len);
    vfs_serving = outer;
    if (rc == 0) {
        tiku_vfs_notify(node);
    }
    return rc;
}

/*---------------------------------------------------------------------------*/

/**
 * @brief List a dynamic directory's children under sub-path @p prefix.
 *
 * @p prefix is "" for the mount root. Prefers list_checked, then list_dir,
 * and falls back to the flat list at the root. Returns the checked status.
 */
static int vfs_list_dynamic(const tiku_vfs_node_t *node, const char *prefix,
                             tiku_vfs_list_fn callback, void *ctx)
{
    vfs_dyn_list_adapter_t ad;
    ad.cb = callback;
    ad.ctx = ctx;
    ad.read_only = node->dyn->read_only;
    if (node->dyn->list_checked != NULL) {
        return node->dyn->list_checked(prefix, vfs_dyn_list_thunk, &ad);
    }
    if (node->dyn->list_dir != NULL) {
        node->dyn->list_dir(prefix, vfs_dyn_list_thunk, &ad);
    } else if (prefix[0] == '\0' && node->dyn->list != NULL) {
        node->dyn->list(vfs_dyn_list_thunk, &ad);
    }
    return 0;
}

int tiku_vfs_list(const char *path, tiku_vfs_list_fn callback, void *ctx)
{
    const tiku_vfs_node_t *node;
    const tiku_vfs_node_t *mount;
    const char *sub = NULL;
    char pbuf[TIKU_VFS_PATHBUF];
    size_t sl;
    unsigned i;
    const tiku_vfs_node_t *child;

    /* With a NULL callback the call only reports whether @p path lists as a
     * directory: 0 or -1. */
    if (callback == NULL) {
        node = tiku_vfs_resolve(path);
        if (node != NULL) {
            return (node->type == TIKU_VFS_DIR) ? 0 : -1;
        }
        mount = vfs_parent_of(path, &sub);
        if (mount != NULL && mount->dyn != NULL && mount->dyn->is_dir != NULL) {
            int kind;

            sub = vfs_dir_name(sub, pbuf);
            kind = (sub != NULL) ? mount->dyn->is_dir(sub) : TIKU_VFS_ENOENT;
            return kind == 1 ? 0 : kind < 0 ? kind : TIKU_VFS_EACCES;
        }
        return (mount != NULL && mount->dyn != NULL &&
                (mount->dyn->list_dir != NULL || mount->dyn->list_checked != NULL)) ? 0 : -1;
    }

    node = tiku_vfs_resolve(path);
    if (node != NULL) {
        if (node->type != TIKU_VFS_DIR) {
            return -1;
        }
        for (i = 0; (child = vfs_child(node, i)) != NULL; i++) {
            callback(child, ctx);
        }
        /* A dynamic dir (e.g. /data) also enumerates its runtime children. */
        if (node->dyn != NULL) {
            return vfs_list_dynamic(node, "", callback, ctx);
        }
        return 0;
    }

    /* Not a static node: maybe a virtual sub-folder of a dynamic store, where
     * the path components after the mount are part of a flat name (path-as-
     * name).  List the mount with that sub-path as the prefix. */
    mount = vfs_parent_of(path, &sub);
    if (mount == NULL || mount->dyn == NULL ||
        (mount->dyn->list_dir == NULL && mount->dyn->list_checked == NULL)) {
        return -1;
    }
    sub = vfs_dir_name(sub, pbuf);
    sl = (sub != NULL) ? strlen(sub) : sizeof pbuf;
    if (sl + 2 > sizeof pbuf) {
        return -1;
    }
    memmove(pbuf, sub, sl);
    pbuf[sl]     = '/';                  /* prefix = "<sub-path>/" */
    pbuf[sl + 1] = '\0';
    return vfs_list_dynamic(mount, pbuf, callback, ctx);
}

/** @brief Probe callback for tiku_vfs_is_dir(): any child flips the flag. */
static void vfs_isdir_probe(const tiku_vfs_node_t *node, void *ctx)
{
    (void)node;
    *(int *)ctx = 1;
}

int tiku_vfs_is_dir(const char *path)
{
    const tiku_vfs_node_t *node = tiku_vfs_resolve(path);
    const tiku_vfs_node_t *mount;
    const char *sub = NULL;
    char pbuf[TIKU_VFS_PATHBUF];
    size_t sl;
    int found = 0;

    if (node != NULL) {
        return (node->type == TIKU_VFS_DIR) ? 1 : 0;
    }
    mount = vfs_parent_of(path, &sub);
    if (mount == NULL || mount->dyn == NULL) {
        return 0;
    }
    sub = vfs_dir_name(sub, pbuf);
    if (sub == NULL) {
        return 0;
    }
    if (mount->dyn->is_dir != NULL) {
        return mount->dyn->is_dir(sub) == 1;
    }
    sl = strlen(sub);
    if (sl + 2 > sizeof pbuf) {
        return 0;
    }
    /* An exact file at this path -> a file, not a directory. */
    if (mount->dyn->read != NULL) {
        char probe[1];
        if (mount->dyn->read(sub, probe, sizeof probe) >= 0) {
            return 0;
        }
    }
    memmove(pbuf, sub, sl);
    pbuf[sl]     = '/';                  /* "<sub-path>/" */
    pbuf[sl + 1] = '\0';
    /* A directory if a mkdir marker exists, or if any child lives under it. */
    if (mount->dyn->read != NULL) {
        char probe[1];
        if (mount->dyn->read(pbuf, probe, sizeof probe) >= 0) {
            return 1;
        }
    }
    if (mount->dyn->list_dir != NULL || mount->dyn->list_checked != NULL) {
        if (vfs_list_dynamic(mount, pbuf, vfs_isdir_probe, &found) < 0) {
            return 0;
        }
    }
    return found;
}

/*---------------------------------------------------------------------------*/
/* WATCH                                                                     */
/*---------------------------------------------------------------------------*/

int8_t tiku_vfs_watch(const char *path, struct tiku_process *p)
{
    const tiku_vfs_node_t *node;
    int8_t free_slot = -1;
    int8_t i;

    if (p == NULL) {
        return -1;
    }
    node = tiku_vfs_resolve(path);
    /* A file, or a directory whose children are dynamic: a write or an
     * unlink of a child notifies the directory. */
    if (node == NULL ||
        (node->type != TIKU_VFS_FILE && node->dyn == NULL)) {
        return -1;
    }

    tiku_atomic_enter();
    for (i = 0; i < TIKU_VFS_WATCH_MAX; i++) {
        if (watch_table[i].node == node && watch_table[i].proc == p) {
            tiku_atomic_exit();
            return i;               /* idempotent: already watching */
        }
        if (watch_table[i].node == NULL && free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        watch_table[free_slot].proc = p;
        watch_table[free_slot].node = node;
    }
    tiku_atomic_exit();

    return free_slot;               /* -1 when the table is full */
}

int8_t tiku_vfs_unwatch(const char *path, struct tiku_process *p)
{
    const tiku_vfs_node_t *node;
    int8_t rc = -1;
    int8_t i;

    node = tiku_vfs_resolve(path);
    if (node == NULL || p == NULL) {
        return -1;
    }

    tiku_atomic_enter();
    for (i = 0; i < TIKU_VFS_WATCH_MAX; i++) {
        if (watch_table[i].node == node && watch_table[i].proc == p) {
            watch_table[i].node = NULL;
            watch_table[i].proc = NULL;
            rc = 0;
            break;
        }
    }
    tiku_atomic_exit();

    return rc;
}

void tiku_vfs_unwatch_all(struct tiku_process *p)
{
    int8_t i;

    if (p == NULL) {
        return;
    }

    tiku_atomic_enter();
    for (i = 0; i < TIKU_VFS_WATCH_MAX; i++) {
        if (watch_table[i].proc == p) {
            watch_table[i].node = NULL;
            watch_table[i].proc = NULL;
        }
    }
    tiku_atomic_exit();
}

/*---------------------------------------------------------------------------*/
/* CHANGE RING                                                               */
/*---------------------------------------------------------------------------*/

/*
 * A fixed ring in SRAM holding the last TIKU_VFS_EVENTS_MAX records.  The
 * drain takes each record once; when a push meets TIKU_VFS_EVENTS_MAX
 * records it has not taken, the oldest of them is dropped and
 * vfs_ev_dropped counts it.  A reader keeps its own position in the ring.
 * GPIO ISRs push through tiku_vfs_notify(), so every update of the ring
 * runs with interrupts masked.
 */
static tiku_vfs_change_t vfs_events[TIKU_VFS_EVENTS_MAX];
static uint8_t  vfs_ev_head;      /* next write slot                       */
static uint8_t  vfs_ev_count;     /* records the drain has not taken       */
static uint8_t  vfs_ev_kept;      /* records in the ring, taken or not     */
static uint32_t vfs_ev_total;     /* records pushed since boot             */
static uint16_t vfs_ev_dropped;

uint32_t tiku_vfs_node_id(const tiku_vfs_node_t *node)
{
    /* The token is the node's address, which static and mounted nodes keep
     * for the boot.  It is for comparison only, never dereferenced. */
    return (uint32_t)(uintptr_t)node;
}

/** @brief Append a record, dropping the oldest when the ring is full. */
static void vfs_events_push(const tiku_vfs_node_t *node, uint8_t op)
{
    tiku_vfs_change_t *r;

    tiku_atomic_enter();
    if (vfs_ev_count >= TIKU_VFS_EVENTS_MAX) {
        vfs_ev_dropped++;
        vfs_ev_count--;
    }
    r = &vfs_events[vfs_ev_head];
    r->node = node;
    r->op = op;
    r->seq = (uint16_t)vfs_ev_total++;
    vfs_ev_head = (uint8_t)((vfs_ev_head + 1u) % TIKU_VFS_EVENTS_MAX);
    vfs_ev_count++;
    if (vfs_ev_kept < TIKU_VFS_EVENTS_MAX) {
        vfs_ev_kept++;
    }
    tiku_atomic_exit();
}

uint8_t tiku_vfs_events_take(tiku_vfs_change_t *out, uint8_t max)
{
    uint8_t n = 0;
    uint8_t tail;

    /* Masked one record at a time, so an ISR waits for one copy at most. */
    while (n < max) {
        tiku_atomic_enter();
        if (vfs_ev_count == 0u) {
            tiku_atomic_exit();
            break;
        }
        tail = (uint8_t)((vfs_ev_head + TIKU_VFS_EVENTS_MAX - vfs_ev_count) %
                         TIKU_VFS_EVENTS_MAX);
        if (out != NULL) {
            out[n] = vfs_events[tail];
        }
        vfs_ev_count--;
        tiku_atomic_exit();
        n++;
    }
    return n;
}

uint8_t tiku_vfs_events_pending(void)
{
    return vfs_ev_count;
}

uint16_t tiku_vfs_events_dropped(void)
{
    return vfs_ev_dropped;
}

const char *tiku_vfs_op_name(uint8_t op)
{
    static const char *const names[] = { "changed", "created", "removed", "moved" };

    return op < sizeof names / sizeof names[0] ? names[op] : "?";
}

void tiku_vfs_events_join(tiku_vfs_reader_t *r)
{
    tiku_atomic_enter();
    r->next = vfs_ev_total;
    r->lost = 0u;
    tiku_atomic_exit();
}

uint8_t tiku_vfs_events_read(tiku_vfs_reader_t *r, tiku_vfs_change_t *out,
                             uint8_t max)
{
    uint8_t n = 0;
    uint32_t behind;

    /* Masked one record at a time, as for the drain. */
    for (;;) {
        tiku_atomic_enter();
        behind = vfs_ev_total - r->next;
        if (behind > vfs_ev_kept) {
            r->lost += behind - vfs_ev_kept;
            r->next = vfs_ev_total - vfs_ev_kept;
            behind = vfs_ev_kept;
        }
        if (behind == 0u || n >= max) {
            tiku_atomic_exit();
            break;
        }
        if (out != NULL) {
            out[n] = vfs_events[(vfs_ev_head + TIKU_VFS_EVENTS_MAX - behind) %
                                TIKU_VFS_EVENTS_MAX];
        }
        r->next++;
        tiku_atomic_exit();
        n++;
    }
    return n;
}

void tiku_vfs_notify_op(const tiku_vfs_node_t *node, tiku_vfs_op_t op)
{
    int8_t i;

    if (node == NULL) {
        return;
    }
    vfs_events_push(node, (uint8_t)op);

#if TIKU_VFS_CACHE_ENABLE
    /* A change means any cached rendering is stale -- drop it before
     * waking watchers, so the re-read they do sees the new value. */
    tiku_vfs_cache_invalidate(node);
#endif

    for (i = 0; i < TIKU_VFS_WATCH_MAX; i++) {
        if (watch_table[i].node == node) {
            tiku_process_post_node(watch_table[i].proc, TIKU_EVENT_VFS, node);
        }
    }
}

void tiku_vfs_notify(const tiku_vfs_node_t *node)
{
    tiku_vfs_notify_op(node, TIKU_VFS_OP_CHANGED);
}

/*---------------------------------------------------------------------------*/
/* INTROSPECTION                                                             */
/*---------------------------------------------------------------------------*/
/*
 * Read-only views of the watch table and of the tree with its mounts, which
 * the /sys/watch and /sys/vfs nodes render.  They run in process context and
 * take no lock: only process context changes the watch table, a handler runs
 * without yielding, and tree nodes keep their addresses for the boot.
 */

uint8_t tiku_vfs_watch_used(void)
{
    uint8_t i, used = 0;

    for (i = 0; i < TIKU_VFS_WATCH_MAX; i++) {
        if (watch_table[i].node != NULL) {
            used++;
        }
    }

    return used;
}

int8_t tiku_vfs_watch_get(uint8_t i, const tiku_vfs_node_t **node,
                          struct tiku_process **proc)
{
    if (i >= TIKU_VFS_WATCH_MAX || watch_table[i].node == NULL) {
        return -1;
    }
    if (node != NULL) {
        *node = watch_table[i].node;
    }
    if (proc != NULL) {
        *proc = watch_table[i].proc;
    }

    return 0;
}

/**
 * @brief Depth-first search for @p target, building its path.
 *
 * Appends "/<child-name>" per level into @p buf and, on reaching @p target,
 * NUL-terminates and returns the length.  The length counts past @p max
 * (snprintf-style); writes stay inside the buffer.
 *
 * @return Path length on success, -1 if @p target is not under @p dir
 */
static int path_find(const tiku_vfs_node_t *dir,
                     const tiku_vfs_node_t *target,
                     char *buf, size_t max, int pos)
{
    unsigned i;
    const tiku_vfs_node_t *c;

    for (i = 0; (c = vfs_child(dir, i)) != NULL; i++) {
        const char *n = c->name;
        int p = pos;

        if ((size_t)p < max) {
            buf[p] = '/';
        }
        p++;
        while (*n != '\0') {
            if ((size_t)p < max) {
                buf[p] = *n;
            }
            p++;
            n++;
        }

        if (c == target) {
            buf[((size_t)p < max) ? (size_t)p : (max - 1)] = '\0';
            return p;
        }
        if (c->type == TIKU_VFS_DIR) {
            int r = path_find(c, target, buf, max, p);
            if (r >= 0) {
                return r;
            }
        }
    }

    return -1;
}

int tiku_vfs_path_of(const tiku_vfs_node_t *node, char *buf, size_t max)
{
    if (node == NULL || vfs_root == NULL || buf == NULL || max == 0) {
        return -1;
    }
    if (node == vfs_root) {
        if (max < 2) {
            buf[0] = '\0';
            return -1;
        }
        buf[0] = '/';
        buf[1] = '\0';
        return 1;
    }

    return path_find(vfs_root, node, buf, max, 0);
}

/** @brief Recursive node counter (this node + all descendants). */
static uint16_t count_rec(const tiku_vfs_node_t *n)
{
    uint16_t total = 1;
    unsigned i;
    const tiku_vfs_node_t *c;

    for (i = 0; (c = vfs_child(n, i)) != NULL; i++) {
        total = (uint16_t)(total + count_rec(c));
    }

    return total;
}

uint16_t tiku_vfs_count(void)
{
    return (vfs_root != NULL) ? count_rec(vfs_root) : 0;
}

/** @brief Recursive max-depth (a leaf is depth 1). */
static uint8_t depth_rec(const tiku_vfs_node_t *n)
{
    unsigned i;
    uint8_t d, deepest = 0;
    const tiku_vfs_node_t *c;

    for (i = 0; (c = vfs_child(n, i)) != NULL; i++) {
        d = depth_rec(c);
        if (d > deepest) {
            deepest = d;
        }
    }

    return (uint8_t)(1 + deepest);
}

uint8_t tiku_vfs_depth(void)
{
    return (vfs_root != NULL) ? depth_rec(vfs_root) : 0;
}

/*---------------------------------------------------------------------------*/
/* MANIFEST                                                                  */
/*---------------------------------------------------------------------------*/
/*
 * One tab-separated line per node, boot mounts included, in six columns:
 * path type perms meta cap id.  type is d or f; perms is rw, r-, -w or --;
 * meta is "-" for an untyped node, else "vtype,unit,fresh,cost[,lo..hi]"
 * then ";read=<policy>", and ";secret" for a secret node; cap is the
 * capability a writer must hold: "-" (open), "hw", "sys", "fs", "net", or
 * "cap" for a combination; id is tiku_vfs_node_id().  A dynamic directory is
 * listed but its runtime children are not.  Only node metadata is read: a
 * manifest calls no handler.
 */
/** @brief Output window and running length of a manifest render. */
typedef struct {
    char    *out;   /**< output buffer                                  */
    size_t   cap;   /**< bytes @ref out takes, from byte @ref from on    */
    uint32_t from;  /**< first byte of the rendering copied to @ref out  */
    uint32_t off;   /**< bytes rendered so far, copied or not           */
    unsigned long skip;  /**< lines left out before the first rendered */
    unsigned long line;  /**< lines seen so far, rendered or not       */
} vfs_manifest_sink_t;

/**
 * @brief Append @p n bytes to the rendering; the part that falls inside the
 *        window [from, from + cap) is copied to its place in the buffer.
 */
static void manifest_put(vfs_manifest_sink_t *s, const char *src, size_t n)
{
    uint32_t lo = s->off;
    uint32_t hi = s->off + (uint32_t)n;
    uint32_t end = s->from + (uint32_t)s->cap;

    if (lo < s->from) {
        lo = s->from;
    }
    if (hi > end) {
        hi = end;
    }
    if (lo < hi) {
        memcpy(s->out + (lo - s->from), src + (lo - s->off),
               (size_t)(hi - lo));
    }
    s->off += (uint32_t)n;
}

/**
 * @brief Manifest token for a node's required write capability.
 *
 * One name per single capability; any combined mask renders as "cap".
 */
static const char *vfs_cap_name(tiku_vfs_cap_t c)
{
    switch (c) {
    case TIKU_VFS_CAP_NONE: return "-";
    case TIKU_VFS_CAP_HW:   return "hw";
    case TIKU_VFS_CAP_SYS:  return "sys";
    case TIKU_VFS_CAP_FS:   return "fs";
    case TIKU_VFS_CAP_NET:  return "net";
    default:                return "cap";   /* combined / other mask */
    }
}

/** @brief Append node @p n's manifest line, under @p path, to @p s. */
static void manifest_line(vfs_manifest_sink_t *s, const char *path,
                          const tiku_vfs_node_t *n)
{
    const tiku_vfs_desc_t *d = n->desc;
    const char *perm = (n->read && n->write) ? "rw"
                     : n->read               ? "r-"
                     : n->write              ? "-w"
                     :                         "--";
    char   meta[72];   /* packed descriptor, read policy, secret flag */
    char   cols[24];   /* the short columns around meta */
    int    m;

    if (s->line++ < s->skip) {
        return;
    }
    /* The descriptor is one comma-separated field; "-" when untyped. */
    if (d == NULL) {
        meta[0] = '-';
        meta[1] = '\0';
    } else if (d->flags & TIKU_VFS_DF_RANGE) {
        (void)snprintf(meta, sizeof meta, "%s,%s,%s,%s,%ld..%ld",
                       VFS_NAME_OF(vfs_vtype_names, d->vtype),
                       VFS_NAME_OF(vfs_unit_names,  d->unit),
                       VFS_NAME_OF(vfs_fresh_names, d->fresh),
                       VFS_NAME_OF(vfs_ecost_names, d->ecost),
                       (long)d->vmin, (long)d->vmax);
    } else {
        (void)snprintf(meta, sizeof meta, "%s,%s,%s,%s",
                       VFS_NAME_OF(vfs_vtype_names, d->vtype),
                       VFS_NAME_OF(vfs_unit_names,  d->unit),
                       VFS_NAME_OF(vfs_fresh_names, d->fresh),
                       VFS_NAME_OF(vfs_ecost_names, d->ecost));
    }

    if (d != NULL) {
        size_t used = strlen(meta);

        (void)snprintf(meta + used, sizeof meta - used, ";read=%s%s",
                       tiku_vfs_read_policy(n),
                       (d->flags & TIKU_VFS_DF_SECRET) ? ";secret" : "");
    }

    manifest_put(s, path, strlen(path));
    m = snprintf(cols, sizeof cols, "\t%c\t%s\t",
                 (n->type == TIKU_VFS_DIR) ? 'd' : 'f', perm);
    manifest_put(s, cols, (m > 0) ? (size_t)m : 0u);
    manifest_put(s, meta, strlen(meta));
    /* The id is the token /sys/vfs/events reports for the same node. */
    m = snprintf(cols, sizeof cols, "\t%s\t%08lx\n",
                 vfs_cap_name(n->req_cap),
                 (unsigned long)tiku_vfs_node_id(n));
    manifest_put(s, cols, (m > 0) ? (size_t)m : 0u);
}

/**
 * @brief Emit a line for each child of @p node, depth first.
 *
 * @p path holds @p node's path (@p pathlen bytes, @p pathcap capacity); a
 * child whose name does not fit is listed under its parent's path.
 */
static void manifest_rec(vfs_manifest_sink_t *s, const tiku_vfs_node_t *node,
                         char *path, size_t pathcap, size_t pathlen)
{
    unsigned i;
    const tiku_vfs_node_t *c;

    for (i = 0; (c = vfs_child(node, i)) != NULL; i++) {
        size_t nlen = strlen(c->name);
        size_t clen = pathlen;

        if (pathlen + 1u + nlen < pathcap) {           /* append "/name" */
            path[pathlen] = '/';
            memcpy(path + pathlen + 1u, c->name, nlen);
            clen = pathlen + 1u + nlen;
            path[clen] = '\0';
        }
        manifest_line(s, path, c);
        if (c->type == TIKU_VFS_DIR) {
            manifest_rec(s, c, path, pathcap, clen);
        }
        path[pathlen] = '\0';                          /* pop back */
    }
}

/**
 * @brief Render the manifest from line @p first on into the window of @p s.
 * @return The length of the lines rendered
 */
static uint32_t manifest_render(vfs_manifest_sink_t *s, unsigned long first)
{
    static const char header[] =
        "# path\ttype\tperms\tmeta(vtype,unit,fresh,cost[,lo..hi])"
        "\tcap\tid\n";
    char path[TIKU_VFS_PATH_MAX];

    s->off = 0u;
    s->skip = first;
    s->line = 0u;
    if (vfs_root == NULL) {
        return 0u;
    }
    /* Self-describing header row: line 0. */
    if (s->line++ >= s->skip) {
        manifest_put(s, header, sizeof header - 1u);
    }
    path[0] = '\0';
    manifest_rec(s, vfs_root, path, sizeof path, 0u);
    return s->off;
}

int tiku_vfs_manifest_from(char *buf, size_t max, unsigned long first)
{
    vfs_manifest_sink_t s;
    uint32_t len;

    s.out = buf;
    s.cap = (buf != NULL && max > 0u) ? max - 1u : 0u;  /* room for a NUL */
    s.from = 0u;
    len = manifest_render(&s, first);
    if (buf != NULL && max > 0u) {
        buf[(len < (uint32_t)s.cap) ? (size_t)len : s.cap] = '\0';
    }
    return (int)len;
}

int tiku_vfs_manifest(char *buf, size_t max)
{
    return tiku_vfs_manifest_from(buf, max, 0ul);
}

int tiku_vfs_manifest_at(uint32_t offset, char *buf, size_t max,
                         uint32_t *total)
{
    vfs_manifest_sink_t s;
    uint32_t len;

    s.out = buf;
    s.cap = (buf != NULL) ? max : 0u;
    s.from = offset;
    len = manifest_render(&s, 0ul);
    if (total != NULL) {
        *total = len;
    }
    if (offset >= len) {
        return 0;
    }
    return (int)(((len - offset) < (uint32_t)s.cap) ? (len - offset)
                                                     : (uint32_t)s.cap);
}

int tiku_vfs_read_lines(const char *path, unsigned long first, char *buf,
                        size_t max)
{
    size_t total;
    int n = vfs_read_path(path, buf, max, &total);
    char *p, *end;

    if (n < 0 || max == 0u) {
        return n;
    }
    if (total >= max && path != NULL &&
        strcmp(path, "/sys/vfs/manifest") == 0) {
        /* Rendered again from the line asked for, so every line of a
         * manifest longer than the buffer is reached by some page. */
        n = tiku_vfs_manifest_from(buf, max, first);
        first = 0ul;
    }
    if (n > (int)max - 1) {
        n = (int)max - 1;
    }
    buf[n] = '\0';
    end = buf + n;
    if ((size_t)n == max - 1u) {
        /* A render cut mid-line ends at its last whole line: a reader
         * counting lines would otherwise skip the cut one's whole copy. */
        while (end > buf && end[-1] != '\n') {
            end--;
        }
        *end = '\0';
    }
    for (p = buf; first > 0ul && p < end; first--) {
        char *nl = memchr(p, '\n', (size_t)(end - p));

        p = (nl != NULL) ? nl + 1 : end;
    }
    n = (int)(end - p);
    memmove(buf, p, (size_t)n + 1u);
    return n;
}
