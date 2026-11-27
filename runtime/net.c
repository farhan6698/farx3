/*
 * Farx - Networking: async HTTP client and TCP sockets integrated
 * with the VM's event loop through non-blocking I/O + poll().
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#define _POSIX_C_SOURCE 200809L
#include "vm.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/socket.h>
#include <unistd.h>

static const char *strcasestr_local(const char *hay, const char *needle);
static bool net_method_hook(VM *vm, Value obj, const char *name, Value *args, int argc, Value *out, bool *is_async);
static bool net_prop_hook(VM *vm, Value obj, const char *name, Value *out);

/* ------------------------------------------------------------------ */
/* IO operation records.                                               */
/* ------------------------------------------------------------------ */
typedef enum { IO_CONNECT, IO_WRITE, IO_READ } IoKind;

typedef struct IoOp {
    IoKind kind;
    int fd;
    ObjFuture *fut;
    Value socket_val;      /* owning TcpSocket (kept alive) */
    char *buf;
    int buf_len, buf_cap;
    i64 want;              /* bytes wanted for read (-1 = until eof/close) */
    bool done_ok;
    struct IoOp *next;
} IoOp;

typedef struct TcpState {
    int fd;
    bool open;
} TcpState;

static IoOp *g_io_ops = NULL;
static TcpState *g_sockets = NULL;
static int g_sockets_len = 0, g_sockets_cap = 0;

static TcpState *tcp_state_new(int fd) {
    if (g_sockets_len >= g_sockets_cap) {
        g_sockets_cap = g_sockets_cap ? g_sockets_cap * 2 : 8;
        g_sockets = xrealloc(g_sockets, sizeof(TcpState) * (size_t)g_sockets_cap);
    }
    TcpState *s = &g_sockets[g_sockets_len++];
    s->fd = fd;
    s->open = true;
    return s;
}

static void io_finish_keep_sock(VM *vm, IoOp *op, Value result);

static void io_add(IoOp *op) {
    op->next = g_io_ops;
    g_io_ops = op;
}

static void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* ------------------------------------------------------------------ */
/* TcpSocket native object.                                            */
/* The Value is OBJ_INSTANCE of a hidden native class; we keep per-    */
/* instance state in the instance's field 0 (fd) + a TcpState side     */
/* table matched by fd.                                                */
/* ------------------------------------------------------------------ */
static ObjClass *g_socket_class = NULL;
static ObjClass *g_response_class = NULL;

static ObjClass *socket_class(VM *vm) {
    if (!g_socket_class) {
        g_socket_class = vm_new_class(vm, "TcpSocket", false);
        g_socket_class->field_count = 1;
        g_socket_class->field_names = xmalloc(sizeof(char *));
        g_socket_class->field_names[0] = "fd";
        g_socket_class->field_defaults = xmalloc(sizeof(BcFn *));
        g_socket_class->field_defaults[0] = NULL;
        g_socket_class->method_count = 0;
        g_socket_class->method_names = xmalloc(sizeof(char *));
        g_socket_class->methods = xmalloc(sizeof(ObjFn *));
    }
    return g_socket_class;
}

static ObjClass *response_class(VM *vm) {
    if (!g_response_class) {
        g_response_class = vm_new_class(vm, "Response", false);
        const char *fields[] = {"status", "body"};
        g_response_class->field_count = 2;
        g_response_class->field_names = xmalloc(sizeof(char *) * 2);
        g_response_class->field_names[0] = "status";
        g_response_class->field_names[1] = "body";
        g_response_class->field_defaults = xmalloc(sizeof(BcFn *) * 2);
        g_response_class->field_defaults[0] = NULL;
        g_response_class->field_defaults[1] = NULL;
        g_response_class->method_count = 0;
        g_response_class->method_names = xmalloc(sizeof(char *));
        g_response_class->methods = xmalloc(sizeof(ObjFn *));
    }
    return g_response_class;
}

/* ------------------------------------------------------------------ */
/* HTTP response parsing.                                              */
/* ------------------------------------------------------------------ */
static Value build_response(VM *vm, int status, const char *body, int body_len) {
    ObjInstance *inst = vm_new_instance(vm, response_class(vm));
    inst->fields[0] = val_int(status);
    inst->fields[1] = val_obj((Obj *)vm_new_string(vm, body, body_len));
    return val_obj((Obj *)inst);
}

/* minimal HTTP/1.1 request over a blocking-then-polling socket */
typedef struct HttpReq {
    int fd;
    ObjFuture *fut;
    char *req;          /* request bytes */
    int req_len, req_sent;
    char *resp;         /* response accumulation */
    int resp_len, resp_cap;
    bool headers_done;
    int content_len;    /* -1 unknown */
    int status;
} HttpReq;

static HttpReq *g_http_reqs = NULL;
static int g_http_len = 0, g_http_cap = 0;

static void http_track(HttpReq *r) {
    if (g_http_len >= g_http_cap) {
        g_http_cap = g_http_cap ? g_http_cap * 2 : 8;
        g_http_reqs = xrealloc(g_http_reqs, sizeof(HttpReq) * (size_t)g_http_cap);
    }
    g_http_reqs[g_http_len++] = *r;
}

static void http_finish(HttpReq *r, VM *vm, Value result, bool ok) {
    close(r->fd);
    vm->pending_io--;
    if (ok) vm_resolve_future(vm, r->fut, result);
    else vm_fail_future(vm, r->fut, result);
    /* remove from list */
    for (int i = 0; i < g_http_len; i++)
        if (&g_http_reqs[i] == r) {
            g_http_reqs[i] = g_http_reqs[--g_http_len];
            break;
        }
}

static void http_parse_headers(HttpReq *r) {
    char *end = strstr(r->resp, "\r\n\r\n");
    if (!end) return;
    *end = 0;
    /* status line: HTTP/1.x NNN ... */
    if (strncmp(r->resp, "HTTP/", 5) == 0) {
        const char *sp = strchr(r->resp, ' ');
        if (sp) r->status = atoi(sp + 1);
    }
    /* content-length */
    const char *cl = strcasestr_local(r->resp, "content-length:");
    if (cl) r->content_len = atoi(cl + 15);
    int header_len = (int)(end - r->resp) + 4;
    memmove(r->resp, r->resp + header_len, (size_t)(r->resp_len - header_len));
    r->resp_len -= header_len;
    r->headers_done = true;
}

static const char *strcasestr_local(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < n && tolower((u8)p[i]) == tolower((u8)needle[i])) i++;
        if (i == n) return p;
    }
    return NULL;
}

static bool http_step(VM *vm, HttpReq *r) {
    if (!r->headers_done) {
        if (r->req_sent < r->req_len) {
            ssize_t n = send(r->fd, r->req + r->req_sent, (size_t)(r->req_len - r->req_sent), 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
                http_finish(r, vm, val_obj((Obj *)vm_new_string_from(vm, "send failed")), false);
                return true;
            }
            r->req_sent += (int)n;
            return false;
        }
        /* reading headers */
        char tmp[4096];
        ssize_t n = recv(r->fd, tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
            http_finish(r, vm, val_obj((Obj *)vm_new_string_from(vm, "recv failed")), false);
            return true;
        }
        if (n == 0) {
            http_finish(r, vm, val_obj((Obj *)vm_new_string_from(vm, "connection closed early")), false);
            return true;
        }
        if (r->resp_len + n > r->resp_cap) {
            while (r->resp_len + n > r->resp_cap) r->resp_cap = r->resp_cap ? r->resp_cap * 2 : 4096;
            r->resp = xrealloc(r->resp, (size_t)r->resp_cap);
        }
        memcpy(r->resp + r->resp_len, tmp, (size_t)n);
        r->resp_len += (int)n;
        r->resp[r->resp_len] = 0;
        if (strstr(r->resp, "\r\n\r\n")) http_parse_headers(r);
        return false;
    }
    /* body */
    char tmp[8192];
    ssize_t n = recv(r->fd, tmp, sizeof(tmp), 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
        http_finish(r, vm, val_obj((Obj *)vm_new_string_from(vm, "recv failed")), false);
        return true;
    }
    if (n == 0) {
        /* connection closed: body complete */
        Value resp = build_response(vm, r->status, r->resp ? r->resp : "", r->resp_len);
        http_finish(r, vm, resp, true);
        return true;
    }
    if (r->resp_len + n > r->resp_cap) {
        while (r->resp_len + n > r->resp_cap) r->resp_cap = r->resp_cap ? r->resp_cap * 2 : 4096;
        r->resp = xrealloc(r->resp, (size_t)r->resp_cap);
    }
    memcpy(r->resp + r->resp_len, tmp, (size_t)n);
    r->resp_len += (int)n;
    r->resp[r->resp_len] = 0;
    if (r->content_len >= 0 && r->resp_len >= r->content_len) {
        Value resp = build_response(vm, r->status, r->resp, r->resp_len);
        http_finish(r, vm, resp, true);
        return true;
    }
    return false;
}

/* URL parsing: scheme://host[:port]/path */
static bool parse_url(const char *url, char *host, int host_sz, int *port, char *path, int path_sz) {
    const char *p = strstr(url, "://");
    if (p) p += 3;
    else p = url;
    const char *slash = strchr(p, '/');
    const char *colon = strchr(p, ':');
    int hl = slash ? (int)(slash - p) : (int)strlen(p);
    if (colon && (!slash || colon < slash)) hl = (int)(colon - p);
    if (hl <= 0 || hl >= host_sz) return false;
    memcpy(host, p, (size_t)hl);
    host[hl] = 0;
    *port = (colon && (!slash || colon < slash)) ? atoi(colon + 1) : 80;
    snprintf(path, (size_t)path_sz, "%s", slash ? slash : "/");
    return true;
}

static Value http_request(VM *vm, const char *method_name, const char *url,
                          const char *body, int body_len) {
    char host[256], path[2048];
    int port;
    if (!parse_url(url, host, sizeof(host), &port, path, sizeof(path))) {
        vm_runtime_error(vm, 0, "invalid URL '%s'", url);
        return val_nil();
    }
    struct hostent *he = gethostbyname(host);
    if (!he) {
        vm_runtime_error(vm, 0, "cannot resolve host '%s'", host);
        return val_nil();
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u16)port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);
    set_nonblocking(fd);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        vm_runtime_error(vm, 0, "connect to %s:%d failed", host, port);
        return val_nil();
    }

    StrBuf req;
    sb_init(&req);
    sb_printf(&req, "%s %s HTTP/1.1\r\n", method_name, path);
    sb_printf(&req, "Host: %s\r\n", host);
    sb_printf(&req, "User-Agent: Farx/%s\r\n", FARX_VERSION);
    sb_printf(&req, "Connection: close\r\n");
    sb_printf(&req, "Content-Length: %d\r\n", body_len);
    sb_printf(&req, "\r\n");
    if (body_len > 0) sb_append_n(&req, body, (size_t)body_len);

    ObjFuture *fut = vm_new_future(vm);
    HttpReq r;
    memset(&r, 0, sizeof(r));
    r.fd = fd;
    r.fut = fut;
    r.req = xstrdup(req.data ? req.data : "");
    r.req_len = (int)req.len;
    r.resp_cap = 4096;
    r.resp = xmalloc((size_t)r.resp_cap);
    r.content_len = -1;
    sb_free(&req);
    http_track(&r);
    vm->pending_io++;
    return val_obj((Obj *)fut);
}

static Value http_get(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "http.get(url: String)");
        return val_nil();
    }
    return http_request(vm, "GET", ((ObjString *)args[0].as.o)->chars, "", 0);
}

static Value http_post(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 2 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING ||
        args[1].kind != VAL_OBJ || args[1].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "http.post(url: String, body: String)");
        return val_nil();
    }
    ObjString *body = (ObjString *)args[1].as.o;
    return http_request(vm, "POST", ((ObjString *)args[0].as.o)->chars,
                        body->chars, body->len);
}

/* ------------------------------------------------------------------ */
/* net module: async TCP client                                        */
/* ------------------------------------------------------------------ */
static Value net_connect(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 2 || args[0].kind != VAL_OBJ || args[1].kind != VAL_INT) {
        vm_runtime_error(vm, 0, "net.tcp_connect(host: String, port: Int)");
        return val_nil();
    }
    const char *host = ((ObjString *)args[0].as.o)->chars;
    int port = (int)args[1].as.i;
    struct hostent *he = gethostbyname(host);
    if (!he) {
        vm_runtime_error(vm, 0, "cannot resolve host '%s'", host);
        return val_nil();
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u16)port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);
    set_nonblocking(fd);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        vm_runtime_error(vm, 0, "connect failed");
        return val_nil();
    }

    ObjInstance *sock = vm_new_instance(vm, socket_class(vm));
    sock->fields[0] = val_int(fd);
    tcp_state_new(fd);

    if (rc == 0) {
        /* connected immediately */
        return val_obj((Obj *)sock);
    }

    /* async connect: returns a Future that resolves to the socket */
    ObjFuture *fut = vm_new_future(vm);
    IoOp *op = xmalloc(sizeof(IoOp));
    memset(op, 0, sizeof(IoOp));
    op->kind = IO_CONNECT;
    op->fd = fd;
    op->fut = fut;
    op->socket_val = val_obj((Obj *)sock);
    io_add(op);
    vm->pending_io++;
    return val_obj((Obj *)fut);
}

/* TcpSocket methods: read(max), write(data), close() — async read/write */
static bool socket_method(VM *vm, Value obj, const char *name, Value *args, int argc, Value *out) {
    if (obj.kind != VAL_OBJ || obj.as.o->kind != OBJ_INSTANCE ||
        ((ObjInstance *)obj.as.o)->cls != socket_class(vm))
        return false;
    ObjInstance *inst = (ObjInstance *)obj.as.o;
    int fd = inst->fields[0].kind == VAL_INT ? (int)inst->fields[0].as.i : -1;

    if (strcmp(name, "write") == 0) {
        if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING) {
            vm_runtime_error(vm, 0, "socket.write(data: String)");
            return false;
        }
        ObjString *data = (ObjString *)args[0].as.o;
        ObjFuture *fut = vm_new_future(vm);
        IoOp *op = xmalloc(sizeof(IoOp));
        memset(op, 0, sizeof(IoOp));
        op->kind = IO_WRITE;
        op->fd = fd;
        op->fut = fut;
        op->socket_val = obj;
        op->buf = xmalloc((size_t)data->len);
        memcpy(op->buf, data->chars, (size_t)data->len);
        op->buf_len = data->len;
        io_add(op);
        vm->pending_io++;
        *out = val_obj((Obj *)fut);
        return true;
    }
    if (strcmp(name, "read") == 0) {
        i64 want = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 4096;
        ObjFuture *fut = vm_new_future(vm);
        IoOp *op = xmalloc(sizeof(IoOp));
        memset(op, 0, sizeof(IoOp));
        op->kind = IO_READ;
        op->fd = fd;
        op->fut = fut;
        op->socket_val = obj;
        op->want = want;
        op->buf_cap = (int)(want > 0 && want < 65536 ? want : 4096);
        op->buf = xmalloc((size_t)op->buf_cap);
        io_add(op);
        vm->pending_io++;
        *out = val_obj((Obj *)fut);
        return true;
    }
    if (strcmp(name, "close") == 0) {
        if (fd >= 0) close(fd);
        for (int i = 0; i < g_sockets_len; i++)
            if (g_sockets[i].fd == fd) g_sockets[i].open = false;
        inst->fields[0] = val_int(-1);
        *out = val_nil();
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Poll hook: called by the scheduler when no task is ready.           */
/* ------------------------------------------------------------------ */
static void io_finish(VM *vm, IoOp *op, Value result, bool ok) {
    close(op->fd);
    for (int i = 0; i < g_sockets_len; i++)
        if (g_sockets[i].fd == op->fd) g_sockets[i].open = false;
    vm->pending_io--;
    if (ok) vm_resolve_future(vm, op->fut, result);
    else vm_fail_future(vm, op->fut, result);
    free(op->buf);
    /* unlink */
    IoOp **p = &g_io_ops;
    while (*p) {
        if (*p == op) { *p = op->next; break; }
        p = &(*p)->next;
    }
    free(op);
}

int vm_net_poll(VM *vm, int timeout_ms) {
    /* build poll set */
    struct pollfd fds[256];
    int n = 0;
    int fd_kind[256]; /* 0 http, 1 io-op */
    HttpReq *fd_http[256];
    IoOp *fd_io[256];

    for (int i = 0; i < g_http_len && n < 256; i++) {
        fds[n].fd = g_http_reqs[i].fd;
        fds[n].events = g_http_reqs[i].headers_done ? POLLIN : (g_http_reqs[i].req_sent < g_http_reqs[i].req_len ? POLLOUT : POLLIN);
        fd_kind[n] = 0;
        fd_http[n] = &g_http_reqs[i];
        n++;
    }
    for (IoOp *op = g_io_ops; op && n < 256; op = op->next) {
        fds[n].fd = op->fd;
        fds[n].events = op->kind == IO_CONNECT ? POLLOUT :
                        op->kind == IO_WRITE ? POLLOUT : POLLIN;
        fd_kind[n] = 1;
        fd_io[n] = op;
        n++;
    }
    if (n == 0) {
        if (timeout_ms > 0) {
            struct timespec ts = { timeout_ms / 1000, (long)(timeout_ms % 1000) * 1000000L };
            nanosleep(&ts, NULL);
        }
        return 0;
    }

    int rc = poll(fds, (nfds_t)n, timeout_ms);
    if (rc <= 0) return 0;

    for (int i = 0; i < n; i++) {
        if (fds[i].revents == 0) continue;
        if (fd_kind[i] == 0) {
            http_step(vm, fd_http[i]);
        } else {
            IoOp *op = fd_io[i];
            if (op->kind == IO_CONNECT) {
                int err = 0;
                socklen_t len = sizeof(err);
                getsockopt(op->fd, SOL_SOCKET, SO_ERROR, &err, &len);
                if (err != 0) {
                    io_finish(vm, op, val_obj((Obj *)vm_new_string_from(vm, "connect failed")), false);
                } else {
                    vm_resolve_future(vm, op->fut, op->socket_val);
                    vm->pending_io--;
                    IoOp **p = &g_io_ops;
                    while (*p) {
                        if (*p == op) { *p = op->next; break; }
                        p = &(*p)->next;
                    }
                    free(op);
                }
            } else if (op->kind == IO_WRITE) {
                ssize_t w = send(op->fd, op->buf, (size_t)op->buf_len, 0);
                if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    io_finish(vm, op, val_obj((Obj *)vm_new_string_from(vm, "write failed")), false);
                } else if (w >= 0) {
                    vm_resolve_future(vm, op->fut, val_int((i64)w));
                    vm->pending_io--;
                    IoOp **p = &g_io_ops;
                    while (*p) {
                        if (*p == op) { *p = op->next; break; }
                        p = &(*p)->next;
                    }
                    free(op->buf);
                    free(op);
                }
            } else { /* IO_READ */
                char tmp[8192];
                ssize_t r = recv(op->fd, tmp, sizeof(tmp), 0);
                if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    io_finish(vm, op, val_obj((Obj *)vm_new_string_from(vm, "read failed")), false);
                } else if (r == 0) {
                    Value out = val_obj((Obj *)vm_new_string(vm, op->buf, op->buf_len));
                    io_finish_keep_sock(vm, op, out);
                } else {
                    if (op->buf_len + r > op->buf_cap) {
                        while (op->buf_len + r > op->buf_cap) op->buf_cap *= 2;
                        op->buf = xrealloc(op->buf, (size_t)op->buf_cap);
                    }
                    memcpy(op->buf + op->buf_len, tmp, (size_t)r);
                    op->buf_len += (int)r;
                    if (op->want >= 0 && op->buf_len >= op->want) {
                        Value out = val_obj((Obj *)vm_new_string(vm, op->buf, op->buf_len));
                        io_finish_keep_sock(vm, op, out);
                    }
                }
            }
        }
    }
    return rc;
}

static void io_finish_keep_sock(VM *vm, IoOp *op, Value result) {
    vm->pending_io--;
    vm_resolve_future(vm, op->fut, result);
    IoOp **p = &g_io_ops;
    while (*p) {
        if (*p == op) { *p = op->next; break; }
        p = &(*p)->next;
    }
    free(op->buf);
    free(op);
}

/* ------------------------------------------------------------------ */
/* Module + hooks registration.                                        */
/* ------------------------------------------------------------------ */
void net_install_hooks(VM *vm) {
    vm->poll_hook = vm_net_poll;
    vm->method_hook = net_method_hook;
    vm->prop_hook = net_prop_hook;
}

static bool net_method_hook(VM *vm, Value obj, const char *name, Value *args, int argc, Value *out, bool *is_async) {
    (void)is_async;
    if (socket_method(vm, obj, name, args, argc, out)) return true;
    /* Response: no methods in v1 */
    return false;
}

static bool net_prop_hook(VM *vm, Value obj, const char *name, Value *out) {
    if (obj.kind == VAL_OBJ && obj.as.o->kind == OBJ_INSTANCE &&
        ((ObjInstance *)obj.as.o)->cls == response_class(vm)) {
        ObjInstance *inst = (ObjInstance *)obj.as.o;
        if (strcmp(name, "status") == 0) { *out = inst->fields[0]; return true; }
        if (strcmp(name, "body") == 0) { *out = inst->fields[1]; return true; }
    }
    return false;
}

ObjModule *net_native_module(VM *vm) {
    ObjModule *m = vm_new_module(vm, "http");
    env_set(&m->globals, "get", val_obj((Obj *)vm_new_native(vm, "get", http_get, 1, false)));
    env_set(&m->globals, "post", val_obj((Obj *)vm_new_native(vm, "post", http_post, 2, false)));
    vm_register_module(vm, m);

    ObjModule *n = vm_new_module(vm, "net");
    env_set(&n->globals, "tcp_connect", val_obj((Obj *)vm_new_native(vm, "tcp_connect", net_connect, 2, false)));
    vm_register_module(vm, n);
    return m;
}

ObjModule *net_module_by_name(VM *vm, const char *name) {
    if (strcmp(name, "http") != 0 && strcmp(name, "net") != 0) return NULL;
    ObjModule *existing = vm_find_module(vm, name);
    if (existing) return existing;
    net_native_module(vm); /* registers both http and net */
    return vm_find_module(vm, name);
}
