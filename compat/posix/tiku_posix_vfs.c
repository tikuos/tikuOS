/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_posix_vfs.c - descriptors and directory streams over the kernel VFS:
 * tiku_vfs_read_at() for reads, tiku_vfs_write() for one value of a node,
 * tiku_vfs_list() for streams.  Each call's kernel work runs on the kernel
 * thread (tiku_thread_call()).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include "tiku_posix.h"
#if TIKU_POSIX_STORE
#include "tiku_posix_store.h"
#endif
#include <kernel/threads/tiku_thread.h>
#include <kernel/vfs/tiku_vfs.h>

/* The tables and the read buffer are touched only on the kernel thread, inside
 * a call.  The authority is set there, and tiku_posix_authority() reads it on
 * the caller's thread. */

/* A descriptor on /sys/vfs/events holds its own reader of the change ring;
 * one opened to write a node holds writes. */
typedef struct {
    uint8_t used;
    uint8_t dir;
    uint8_t reads, writes, events, character;
    uint32_t offset;
    tiku_vfs_reader_t reader;
    char path[TIKU_VFS_PATH_MAX];
} posix_fd_t;

typedef struct {
    uint8_t used;
    uint16_t position;
    char path[TIKU_VFS_PATH_MAX];
    struct dirent entry;
} posix_dir_t;

static posix_fd_t fds[TIKU_POSIX_FDS];
static posix_dir_t dirs[TIKU_POSIX_DIRS];
static char scratch[TIKU_POSIX_READ_MAX];
static tiku_vfs_cap_t authority = TIKU_VFS_CAP_NONE;

/* One call's arguments and results, on the caller's stack until it returns.
 * Its operation, op_*(), runs on the kernel thread and returns 0 or more, or a
 * negative errno. */
struct posix_call;
typedef int (*posix_op_t)(struct posix_call *c);
struct posix_call {
    posix_op_t op;
    const char *path;
    int flags, fd, cmd, whence;
    void *buf;
    size_t n;
    off_t offset;
    struct stat *st;
    DIR *dir;
    struct dirent *entry;
    tiku_vfs_cap_t cap;
};

/*---------------------------------------------------------------------------*/
/* PATHS AND NODES                                                           */
/*---------------------------------------------------------------------------*/

/** @brief The errno for a negative VFS status. */
static int vfs_errno(int status)
{
    switch (status) {
    case TIKU_VFS_ENOENT: return ENOENT;
    case TIKU_VFS_EACCES: return EACCES;
    case TIKU_VFS_EINVAL: return EINVAL;
    case TIKU_VFS_EPERM:  return EPERM;
    case TIKU_VFS_EBUSY:  return EBUSY;
    default:              return EIO;
    }
}

/** @brief 0 for an absolute path that fits the VFS, else a negative errno. */
static int path_ok(const char *path)
{
    size_t len = 0;

    if (path == NULL) return -EINVAL;
    if (path[0] != '/') return -ENOENT;
    while (path[len] != '\0') {
        if (++len >= TIKU_VFS_PATH_MAX) return -ENAMETOOLONG;
    }
    return 0;
}

/** @brief Whether static node @p node can be read. */
static int node_reads(const tiku_vfs_node_t *node)
{
    return node->read != NULL || (node->desc != NULL && node->desc->read_at != NULL);
}

/** @brief What @p path names: 1 a directory, 0 a file, or a negative errno.
 *         A static node is not read, so a read with an effect is not made;
 *         a dynamic directory's child must be readable. */
static int node_kind(const char *path)
{
    const tiku_vfs_node_t *node;
    int r;

    if (tiku_vfs_is_dir(path)) return 1;
    node = tiku_vfs_resolve(path);
    if (node != NULL) return 0;
    /* A dynamic directory's child: its first byte, from the store. */
    r = tiku_vfs_read_at(path, 0u, scratch, 1u, NULL);
    return r < 0 ? -vfs_errno(r) : 0;
}

/** @brief @p fd's descriptor, or NULL when it is not open in this group. */
static posix_fd_t *fd_slot(int fd)
{
    int i = fd - TIKU_POSIX_FD_BASE;

    return (i >= 0 && i < TIKU_POSIX_FDS && fds[i].used) ? &fds[i] : NULL;
}

/** @brief @p dir's stream, or NULL when it is not an open one of the table. */
static posix_dir_t *dir_slot(const DIR *dir)
{
    for (int i = 0; i < TIKU_POSIX_DIRS; i++) {
        if (dir == (const DIR *)&dirs[i]) return dirs[i].used ? &dirs[i] : NULL;
    }
    return NULL;
}

/** @brief Continue the 32-bit FNV-1a hash @p h over @p n bytes at @p s. */
static uint32_t fnv(uint32_t h, const char *s, size_t n)
{
    while (n-- != 0u) {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

/** @brief A node's number: FNV-1a over its path's components, each hashed
 *         as "/name", then @p child's when it is not NULL.  However the path
 *         is spelled, doubled or trailing slashes included, the same node
 *         gives the same number, never 0. */
static uint32_t node_id(const char *path, const char *child)
{
    uint32_t h = 2166136261u;
    const char *p = path, *start;
    int named = 0;

    while (*p != '\0') {
        while (*p == '/') p++;
        start = p;
        while (*p != '\0' && *p != '/') p++;
        if (p > start) {
            h = fnv(fnv(h, "/", 1u), start, (size_t)(p - start));
            named = 1;
        }
    }
    if (child != NULL) {
        h = fnv(fnv(h, "/", 1u), child, strlen(child));
        named = 1;
    }
    if (!named) h = fnv(h, "/", 1u);
    return h != 0u ? h : 1u;
}

/** @brief Whether @p node, which may be NULL, is a character device. */
static int node_character(const tiku_vfs_node_t *node)
{
    return node != NULL && node->desc != NULL && (node->desc->flags & TIKU_VFS_DF_CHAR);
}

/** @brief A stat of @p path: a directory, or a file whose mode bits are its
 *         node's handlers, read 0444 and write 0200; a dynamic directory's
 *         child is 0444. */
static void fill_stat(struct stat *st, int dir, const char *path)
{
    const tiku_vfs_node_t *node = dir ? NULL : tiku_vfs_resolve(path);

    memset(st, 0, sizeof *st);
    st->st_mode = dir ? (S_IFDIR | 0555)
                : node == NULL ? (S_IFREG | 0444)
                : (mode_t)((node_character(node) ? S_IFCHR : S_IFREG) | (node_reads(node) ? 0444 : 0) |
                           (node->write != NULL ? 0200 : 0));
    st->st_nlink = 1;
    st->st_ino = (ino_t)node_id(path, NULL);
}

/*---------------------------------------------------------------------------*/
/* DESCRIPTORS                                                               */
/*---------------------------------------------------------------------------*/

/**
 * @brief Open a directory or a readable node to read, or a writable static
 *        node to write.
 *
 * O_CREAT, O_TRUNC and O_APPEND count as writing, though no node is created and
 * O_APPEND is refused.  A descriptor on /sys/vfs/events starts at the change
 * ring's end.
 *
 * @return the descriptor, or a negative errno
 */
static int op_open(struct posix_call *c)
{
    int acc = c->flags & O_ACCMODE, kind = path_ok(c->path),
        write = acc != O_RDONLY || (c->flags & (O_CREAT | O_TRUNC | O_APPEND)) != 0,
        read = acc != O_WRONLY;
    const tiku_vfs_node_t *node;

    if (kind == 0) kind = node_kind(c->path);
    if (kind == -ENOENT && (c->flags & O_CREAT)) return -EROFS;
    if (kind < 0) return kind;
    if (kind == 1 && acc != O_RDONLY) return -EISDIR;
#ifdef O_DIRECTORY
    if ((c->flags & O_DIRECTORY) && kind != 1) return -ENOTDIR;
#endif
    node = kind == 1 ? NULL : tiku_vfs_resolve(c->path);
    if (write) {
        /* A static node's value is replaced by each write: it is not
         * appended to, and a dynamic directory's child is not written. */
        if (kind == 1 || node == NULL) return -EROFS;
        if (node->write == NULL) return -EACCES;
        if (c->flags & O_APPEND) return -EINVAL;
    }
    if (read && node != NULL && !node_reads(node)) return -EACCES;
    for (int i = 0; i < TIKU_POSIX_FDS; i++) {
        if (!fds[i].used) {
            fds[i] = (posix_fd_t){ .used = 1u, .dir = (uint8_t)kind,
                                   .reads = (uint8_t)read, .writes = (uint8_t)write };
            fds[i].character = (uint8_t)node_character(node);
            fds[i].events = node != NULL && node == tiku_vfs_resolve("/sys/vfs/events");
            if (fds[i].events) tiku_vfs_events_join(&fds[i].reader);
            strcpy(fds[i].path, c->path);
            return TIKU_POSIX_FD_BASE + i;
        }
    }
    return -EMFILE;
}

/* A record's line, "<op>\t<id>\t<seq>\n", is at most this long, and the
 * closing "# <n> read, <lost> lost\n" line this. */
#define EVENT_LINE_MAX 24u
#define EVENT_END_MAX 32u

/** @brief Render the records after @p f's reader position as /sys/vfs/events
 *         renders its own, whole lines only, then "# <n> read, <lost>
 *         lost": the records lost to this reader in total. */
static int events_read(posix_fd_t *f, struct posix_call *c)
{
    tiku_vfs_change_t rec[TIKU_VFS_EVENTS_MAX];
    size_t room = c->n < sizeof scratch ? c->n : sizeof scratch, want;
    uint8_t n, i;
    int off = 0;

    if (room < EVENT_LINE_MAX + EVENT_END_MAX) return -EINVAL;
    want = (room - EVENT_END_MAX) / EVENT_LINE_MAX;
    if (want > TIKU_VFS_EVENTS_MAX) want = TIKU_VFS_EVENTS_MAX;
    n = tiku_vfs_events_read(&f->reader, rec, (uint8_t)want);
    for (i = 0; i < n; i++) {
        off += snprintf(scratch + off, sizeof scratch - (size_t)off, "%s\t%08lx\t%u\n",
                        tiku_vfs_op_name(rec[i].op),
                        (unsigned long)tiku_vfs_node_id(rec[i].node), (unsigned)rec[i].seq);
    }
    off += snprintf(scratch + off, sizeof scratch - (size_t)off, "# %u read, %lu lost\n",
                    (unsigned)n, (unsigned long)f->reader.lost);
    memcpy(c->buf, scratch, (size_t)off);
    return off;
}

/**
 * @brief Copy up to TIKU_POSIX_READ_MAX bytes of the node's text at the
 *        descriptor's offset, and advance it.
 *
 * A character device is read straight into the caller's buffer and has no
 * offset; /sys/vfs/events goes to events_read().
 *
 * @return the bytes read, 0 at the end, or a negative errno
 */
static int op_read(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);
    int r;
    size_t m;

    if (f == NULL || !f->reads) return -EBADF;
    if (f->dir) return -EISDIR;
    if (c->n == 0u) return 0;
    if (f->character) {
        r = tiku_vfs_read_at(f->path, 0, c->buf, c->n, NULL);
        return r < 0 ? -vfs_errno(r) : r;
    }
    if (f->events) return events_read(f, c);
    r = tiku_vfs_read_at(f->path, f->offset, scratch, sizeof scratch, NULL);
    if (r < 0) return -vfs_errno(r);
    m = ((size_t)r < c->n) ? (size_t)r : c->n;
    memcpy(c->buf, scratch, m);
    f->offset += (uint32_t)m;
    return (int)m;
}

/** @brief One write of a node's value: the node's handler takes the bytes
 *         whole, under the library's authority. */
static int op_write(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);
    int r;

    if (f == NULL || !f->writes) return -EBADF;
    if (c->n == 0u) return 0;
    r = tiku_vfs_write(f->path, (const char *)c->buf, c->n);
    return r < 0 ? -vfs_errno(r) : (int)c->n;
}

/** @brief Set the descriptor's offset, by SEEK_SET or SEEK_CUR; the offset, or
 *         -EINVAL for SEEK_END, a directory or an offset outside 0..INT_MAX,
 *         or -ESPIPE for a character device. */
static int op_lseek(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);
    long long to;

    if (f == NULL) return -EBADF;
    if (f->character) return -ESPIPE;
    if (f->dir) return -EINVAL;
    if (c->whence == SEEK_SET) to = (long long)c->offset;
    else if (c->whence == SEEK_CUR) to = (long long)f->offset + (long long)c->offset;
    else return -EINVAL;
    if (to < 0 || to > INT_MAX) return -EINVAL;
    f->offset = (uint32_t)to;
    return (int)to;
}

/** @brief Free the descriptor. */
static int op_close(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);

    if (f == NULL) return -EBADF;
    f->used = 0u;
    return 0;
}

/** @brief F_GETFL: the access mode.  F_GETFD and F_SETFD: 0, no flag being
 *         kept.  Any other command is -EINVAL. */
static int op_fcntl(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);

    if (f == NULL) return -EBADF;
    if (c->cmd == F_GETFL) return f->reads ? (f->writes ? O_RDWR : O_RDONLY) : O_WRONLY;
    if (c->cmd == F_GETFD || c->cmd == F_SETFD) return 0;
    return -EINVAL;
}

/** @brief fill_stat() of the path the descriptor was opened with. */
static int op_fstat(struct posix_call *c)
{
    posix_fd_t *f = fd_slot(c->fd);

    if (f == NULL) return -EBADF;
    fill_stat(c->st, f->dir, f->path);
    return 0;
}

/** @brief fill_stat() of a path, which node_kind() looks up unopened. */
static int op_stat(struct posix_call *c)
{
    int kind = path_ok(c->path);

    if (kind == 0) kind = node_kind(c->path);
    if (kind < 0) return kind;
    fill_stat(c->st, kind, c->path);
    return 0;
}

/** @brief 1 when c->fd is open in this group, else 0. */
static int op_is_open(struct posix_call *c)
{
    return fd_slot(c->fd) != NULL;
}

/*---------------------------------------------------------------------------*/
/* DIRECTORY STREAMS                                                         */
/*---------------------------------------------------------------------------*/

/** @brief Open a stream on a directory, at its first child, into c->dir;
 *         -ENOTDIR for a file, -EMFILE with TIKU_POSIX_DIRS open. */
static int op_opendir(struct posix_call *c)
{
    int kind = path_ok(c->path);

    if (kind == 0) kind = node_kind(c->path);
    if (kind < 0) return kind;
    if (kind != 1) return -ENOTDIR;
    for (int i = 0; i < TIKU_POSIX_DIRS; i++) {
        if (!dirs[i].used) {
            dirs[i].used = 1u;
            dirs[i].position = 0u;
            strcpy(dirs[i].path, c->path);
            c->dir = (DIR *)&dirs[i];
            return 0;
        }
    }
    return -EMFILE;
}

/* tiku_vfs_list()'s walk for one entry: the child at position want. */
struct posix_pick {
    posix_dir_t *d;
    uint16_t want, seen;
    uint8_t found;
};

/** @brief tiku_vfs_list()'s callback: the wanted child's name, cut to d_name,
 *         type and number into the stream's entry. */
static void pick_child(const tiku_vfs_node_t *node, void *ctx)
{
    struct posix_pick *p = ctx;

    if (p->seen++ != p->want) return;
    strncpy(p->d->entry.d_name, node->name, sizeof p->d->entry.d_name - 1u);
    p->d->entry.d_name[sizeof p->d->entry.d_name - 1u] = '\0';
    p->d->entry.d_type = (node->type == TIKU_VFS_DIR) ? DT_DIR :
                         node_character(node) ? DT_CHR : DT_REG;
    p->d->entry.d_ino = (ino_t)node_id(p->d->path, p->d->entry.d_name);
    p->found = 1u;
}

/**
 * @brief The child at the stream's position into its entry, and advance.
 *
 * Each call lists the directory from its first child, so a child that comes or
 * goes ahead of the position moves the ones after it by one.
 *
 * @return 1 with c->entry set, 0 at the end, or a negative errno
 */
static int op_readdir(struct posix_call *c)
{
    posix_dir_t *d = dir_slot(c->dir);
    struct posix_pick pick;
    int r;

    if (d == NULL) return -EBADF;
    pick.d = d;
    pick.want = d->position;
    pick.seen = 0u;
    pick.found = 0u;
    r = tiku_vfs_list(d->path, pick_child, &pick);
    if (r < 0 && !pick.found) return -vfs_errno(r);
    if (!pick.found) return 0;
    d->position++;
    c->entry = &d->entry;
    return 1;
}

/** @brief Move the stream back to its first child. */
static int op_rewinddir(struct posix_call *c)
{
    posix_dir_t *d = dir_slot(c->dir);

    if (d == NULL) return -EBADF;
    d->position = 0u;
    return 0;
}

/** @brief Free the stream, whose last entry goes with it. */
static int op_closedir(struct posix_call *c)
{
    posix_dir_t *d = dir_slot(c->dir);

    if (d == NULL) return -EBADF;
    d->used = 0u;
    return 0;
}

/** @brief 1 when c->dir is an open stream of the table, else 0. */
static int op_is_dir_stream(struct posix_call *c)
{
    return dir_slot(c->dir) != NULL;
}

/*---------------------------------------------------------------------------*/
/* CALLS ON THE KERNEL THREAD                                                */
/*---------------------------------------------------------------------------*/

/** @brief Set the authority later calls run under; returns the one before. */
static int op_authority(struct posix_call *c)
{
    int previous = authority;

    authority = c->cap;
    return previous;
}

/** @brief On the kernel thread: the operation under the library's authority,
 *         and the caller's authority back on every return. */
static int run(void *arg)
{
    struct posix_call *c = arg;
    tiku_vfs_cap_t caller = tiku_vfs_caller_cap_set(authority);
    int r = c->op(c);

    (void)tiku_vfs_caller_cap_set(caller);
    return r;
}

/** @brief Run @p op on the kernel thread; a negative result sets errno on
 *         the caller's thread and returns -1. */
static int call(posix_op_t op, struct posix_call *c)
{
    int r;

    c->op = op;
    r = tiku_thread_call(run, c);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return r;
}

#if TIKU_POSIX_STORE
uint32_t tiku_posix_node_number(const char *path)
{
    return node_id(path, NULL);
}

/* With the store group linked, its paths and descriptors are its own, but
 * for a static node under its directory. */
#define TO_STORE_PATH(path, call) \
    do { \
        if (tiku_posix_store_path(path)) { \
            int to_store = (call); \
            if (to_store != TIKU_POSIX_STORE_FOREIGN) return to_store; \
        } \
    } while (0)
#define TO_STORE_FD(fd, call) \
    do { if (tiku_posix_store_fd(fd)) return call; } while (0)
#else
#define TO_STORE_PATH(path, call) do { } while (0)
#define TO_STORE_FD(fd, call) do { } while (0)
#endif

/*---------------------------------------------------------------------------*/
/* PUBLIC CALLS                                                              */
/*---------------------------------------------------------------------------*/

int tiku_posix_open(const char *path, int flags)
{
    struct posix_call c = { 0 };

    TO_STORE_PATH(path, tiku_posix_store_open(path, flags));
    c.path = path;
    c.flags = flags;
    return call(op_open, &c);
}

ssize_t tiku_posix_read(int fd, void *buf, size_t n)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_read(fd, buf, n));
    if (buf == NULL && n != 0u) {
        errno = EFAULT;
        return -1;
    }
    c.fd = fd;
    c.buf = buf;
    c.n = n;
    return call(op_read, &c);
}

ssize_t tiku_posix_write(int fd, const void *buf, size_t n)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_write(fd, buf, n));
    if (buf == NULL && n != 0u) {
        errno = EFAULT;
        return -1;
    }
    c.fd = fd;
    c.buf = (void *)buf;
    c.n = n;
    return call(op_write, &c);
}

off_t tiku_posix_lseek(int fd, off_t offset, int whence)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_lseek(fd, offset, whence));
    c.fd = fd;
    c.offset = offset;
    c.whence = whence;
    return call(op_lseek, &c);
}

int tiku_posix_close(int fd)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_close(fd));
    c.fd = fd;
    return call(op_close, &c);
}

int tiku_posix_fcntl(int fd, int cmd)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_fcntl(fd, cmd));
    c.fd = fd;
    c.cmd = cmd;
    return call(op_fcntl, &c);
}

int tiku_posix_fstat(int fd, struct stat *st)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_fstat(fd, st));
    if (st == NULL) {
        errno = EFAULT;
        return -1;
    }
    c.fd = fd;
    c.st = st;
    return call(op_fstat, &c);
}

int tiku_posix_stat(const char *path, struct stat *st)
{
    struct posix_call c = { 0 };

    TO_STORE_PATH(path, tiku_posix_store_stat(path, st));
    if (st == NULL) {
        errno = EFAULT;
        return -1;
    }
    c.path = path;
    c.st = st;
    return call(op_stat, &c);
}

int tiku_posix_is_open(int fd)
{
    struct posix_call c = { 0 };

    TO_STORE_FD(fd, tiku_posix_store_is_open(fd));
    c.fd = fd;
    return call(op_is_open, &c) > 0;
}

DIR *tiku_posix_opendir(const char *path)
{
    struct posix_call c = { 0 };

    c.path = path;
    return call(op_opendir, &c) < 0 ? NULL : c.dir;
}

struct dirent *tiku_posix_readdir(DIR *dir)
{
    struct posix_call c = { 0 };

    c.dir = dir;
    return call(op_readdir, &c) > 0 ? c.entry : NULL;
}

void tiku_posix_rewinddir(DIR *dir)
{
    struct posix_call c = { 0 };

    c.dir = dir;
    (void)call(op_rewinddir, &c);
}

int tiku_posix_closedir(DIR *dir)
{
    struct posix_call c = { 0 };

    c.dir = dir;
    return call(op_closedir, &c);
}

int tiku_posix_is_dir_stream(const DIR *dir)
{
    struct posix_call c = { 0 };

    c.dir = (DIR *)(uintptr_t)dir;
    return call(op_is_dir_stream, &c) > 0;
}

uint8_t tiku_posix_authority(void)
{
    return authority;
}

uint8_t tiku_posix_authority_set(uint8_t cap)
{
    struct posix_call c = { 0 };

    c.cap = (tiku_vfs_cap_t)cap;
    return (uint8_t)call(op_authority, &c);
}
