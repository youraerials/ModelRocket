// Rocket.proc / Rocket.fs / Rocket.system and timers.
//
// Processes are the app's way out to the rest of the system: podman, flatpak
// and curl are all driven by spawning them and reading their output as it
// arrives, so the host needs no HTTP client or container bindings of its own.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "rt.h"

// ----- timers -----

#define MAX_TIMERS 256
static struct timer {
    bool used;
    int id;
    int64_t due;
    int interval;      // 0 = one shot
    JSValue fn;
} timers[MAX_TIMERS];
static int next_timer_id = 1;

static JSValue add_timer(JSContext *ctx, int argc, JSValueConst *argv, bool repeat) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "timer needs a function");
    int32_t ms = 0;
    if (argc > 1) JS_ToInt32(ctx, &ms, argv[1]);
    if (ms < 0) ms = 0;
    if (repeat && ms < 1) ms = 1;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].used) continue;
        timers[i].used = true;
        timers[i].id = next_timer_id++;
        timers[i].due = rt_now_ms() + ms;
        timers[i].interval = repeat ? ms : 0;
        timers[i].fn = JS_DupValue(ctx, argv[0]);
        return JS_NewInt32(ctx, timers[i].id);
    }
    return JS_ThrowRangeError(ctx, "too many timers");
}

static JSValue js_set_timeout(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return add_timer(ctx, argc, argv, false); }
static JSValue js_set_interval(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return add_timer(ctx, argc, argv, true); }

static JSValue js_clear_timer(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    int32_t id = 0;
    if (argc > 0) JS_ToInt32(ctx, &id, argv[0]);
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].used && timers[i].id == id) {
            timers[i].used = false;
            JS_FreeValue(ctx, timers[i].fn);
        }
    }
    return JS_UNDEFINED;
}

int sys_next_timeout(void) {
    int64_t now = rt_now_ms(), best = -1;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!timers[i].used) continue;
        int64_t d = timers[i].due - now;
        if (d < 0) d = 0;
        if (best < 0 || d < best) best = d;
    }
    return (int)best;
}

void sys_fire_timers(void) {
    int64_t now = rt_now_ms();
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!timers[i].used || timers[i].due > now) continue;
        JSValue fn = JS_DupValue(RT.ctx, timers[i].fn);
        if (timers[i].interval) {
            timers[i].due = now + timers[i].interval;
        } else {
            timers[i].used = false;
            JS_FreeValue(RT.ctx, timers[i].fn);
        }
        JSValue r = JS_Call(RT.ctx, fn, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r)) rt_report_exception();
        JS_FreeValue(RT.ctx, r);
        JS_FreeValue(RT.ctx, fn);
        rt_run_jobs();
    }
}

// ----- processes -----

#define MAX_PROCS 64
struct stream {
    int fd;
    JSValue cb;
    char tail[8];      // bytes of a UTF-8 sequence split across two reads
    int tail_len;
};
static struct proc {
    bool used;
    pid_t pid;
    int in_fd;
    struct stream out, err;
    JSValue on_exit;
    bool reaped;
    int status;
} procs[MAX_PROCS];

static void set_nonblock(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void call1(JSValue fn, JSValue arg) {
    if (JS_IsFunction(RT.ctx, fn)) {
        JSValue f = JS_DupValue(RT.ctx, fn);
        JSValue r = JS_Call(RT.ctx, f, JS_UNDEFINED, 1, &arg);
        if (JS_IsException(r)) rt_report_exception();
        JS_FreeValue(RT.ctx, r);
        JS_FreeValue(RT.ctx, f);
    }
    JS_FreeValue(RT.ctx, arg);
    rt_run_jobs();
}

// How many bytes at the end of buf are the start of an unfinished UTF-8 sequence
static int incomplete_tail(const char *buf, int len) {
    for (int back = 1; back <= 3 && back <= len; back++) {
        unsigned char c = (unsigned char)buf[len - back];
        if ((c & 0xC0) == 0x80) continue;             // continuation byte, keep looking for the lead
        int need = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        return need > back ? back : 0;
    }
    return 0;
}

static void read_stream(struct stream *s) {
    char buf[16384 + 8];
    for (;;) {
        memcpy(buf, s->tail, s->tail_len);
        ssize_t n = read(s->fd, buf + s->tail_len, 16384);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) return;
        }
        if (n <= 0) {
            if (s->tail_len) call1(s->cb, JS_NewStringLen(RT.ctx, s->tail, s->tail_len));
            s->tail_len = 0;
            close(s->fd);
            s->fd = -1;
            return;
        }
        int len = s->tail_len + (int)n;
        int hold = incomplete_tail(buf, len);
        s->tail_len = hold;
        memcpy(s->tail, buf + len - hold, hold);
        if (len - hold > 0) call1(s->cb, JS_NewStringLen(RT.ctx, buf, len - hold));
        if (s->fd < 0) return;   // the callback killed and released the process
    }
}

static void free_proc(struct proc *p) {
    if (p->in_fd >= 0) close(p->in_fd);
    if (p->out.fd >= 0) close(p->out.fd);
    if (p->err.fd >= 0) close(p->err.fd);
    JS_FreeValue(RT.ctx, p->out.cb);
    JS_FreeValue(RT.ctx, p->err.cb);
    JS_FreeValue(RT.ctx, p->on_exit);
    p->used = false;
}

int sys_poll_fds(void *vfds, int max) {
    struct pollfd *fds = vfds;
    int n = 0;
    for (int i = 0; i < MAX_PROCS && n + 2 <= max; i++) {
        if (!procs[i].used) continue;
        if (procs[i].out.fd >= 0) { fds[n].fd = procs[i].out.fd; fds[n].events = POLLIN; fds[n].revents = 0; n++; }
        if (procs[i].err.fd >= 0) { fds[n].fd = procs[i].err.fd; fds[n].events = POLLIN; fds[n].revents = 0; n++; }
    }
    return n;
}

void sys_dispatch_fds(void *vfds, int n) {
    struct pollfd *fds = vfds;
    for (int k = 0; k < n; k++) {
        if (!(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
        for (int i = 0; i < MAX_PROCS; i++) {
            if (!procs[i].used) continue;
            if (procs[i].out.fd == fds[k].fd) { read_stream(&procs[i].out); break; }
            if (procs[i].err.fd == fds[k].fd) { read_stream(&procs[i].err); break; }
        }
    }
}

// Collect exited children; onExit fires once the process is gone and both pipes have drained
void sys_reap(void) {
    for (int i = 0; i < MAX_PROCS; i++) {
        struct proc *p = &procs[i];
        if (!p->used) continue;
        if (!p->reaped) {
            int st;
            pid_t r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid) {
                p->reaped = true;
                p->status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
            } else if (r < 0 && errno == ECHILD) {
                p->reaped = true;
                p->status = -1;
            }
        }
        if (p->reaped && p->out.fd < 0 && p->err.fd < 0) {
            JSValue cb = JS_DupValue(RT.ctx, p->on_exit);
            int status = p->status;
            free_proc(p);
            call1(cb, JS_NewInt32(RT.ctx, status));
            JS_FreeValue(RT.ctx, cb);
        }
    }
}

bool sys_has_work(void) {
    for (int i = 0; i < MAX_PROCS; i++) if (procs[i].used) return true;
    for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].used) return true;
    return false;
}

static char **argv_from_js(JSContext *ctx, JSValueConst arr) {
    int64_t len = 0;
    if (!JS_IsArray(arr) || JS_GetLength(ctx, arr, &len) || len < 1) return NULL;
    char **out = calloc(len + 1, sizeof(char *));
    for (int64_t i = 0; i < len; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        const char *s = JS_ToCString(ctx, v);
        out[i] = strdup(s ? s : "");
        if (s) JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, v);
    }
    return out;
}

static void free_argv(char **a) {
    for (int i = 0; a && a[i]; i++) free(a[i]);
    free(a);
}

// spawn(argv, { onStdout, onStderr, onExit, stdin, detach, env: {K: V} }) -> pid
// detach: the child outlives this app and is not tracked (used to launch apps).
static JSValue p_spawn(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    char **args = argc > 0 ? argv_from_js(ctx, argv[0]) : NULL;
    if (!args) return JS_ThrowTypeError(ctx, "spawn needs a non-empty argv array");
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    bool has_opts = JS_IsObject(opts);

    JSValue v_detach = has_opts ? JS_GetPropertyStr(ctx, opts, "detach") : JS_UNDEFINED;
    bool detach = JS_ToBool(ctx, v_detach) > 0;
    JS_FreeValue(ctx, v_detach);

    // Environment additions, resolved before forking
    char **env_kv = NULL;
    int env_n = 0;
    JSValue v_env = has_opts ? JS_GetPropertyStr(ctx, opts, "env") : JS_UNDEFINED;
    if (JS_IsObject(v_env)) {
        JSPropertyEnum *tab;
        uint32_t tab_len;
        if (!JS_GetOwnPropertyNames(ctx, &tab, &tab_len, v_env, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) {
            env_kv = calloc(tab_len * 2 + 1, sizeof(char *));
            for (uint32_t i = 0; i < tab_len; i++) {
                const char *k = JS_AtomToCString(ctx, tab[i].atom);
                JSValue val = JS_GetProperty(ctx, v_env, tab[i].atom);
                const char *vs = JS_ToCString(ctx, val);
                env_kv[env_n++] = strdup(k ? k : "");
                env_kv[env_n++] = strdup(vs ? vs : "");
                if (k) JS_FreeCString(ctx, k);
                if (vs) JS_FreeCString(ctx, vs);
                JS_FreeValue(ctx, val);
            }
            JS_FreePropertyEnum(ctx, tab, tab_len);
        }
    }
    JS_FreeValue(ctx, v_env);

    struct proc *p = NULL;
    if (!detach) {
        for (int i = 0; i < MAX_PROCS; i++) if (!procs[i].used) { p = &procs[i]; break; }
        if (!p) { free_argv(args); free_argv(env_kv); return JS_ThrowRangeError(ctx, "too many processes"); }
    }

    int in_pipe[2] = { -1, -1 }, out_pipe[2] = { -1, -1 }, err_pipe[2] = { -1, -1 };
    if (!detach && (pipe(in_pipe) || pipe(out_pipe) || pipe(err_pipe))) {
        free_argv(args); free_argv(env_kv);
        return JS_ThrowInternalError(ctx, "pipe failed: %s", strerror(errno));
    }

    pid_t pid = fork();
    if (pid < 0) {
        free_argv(args); free_argv(env_kv);
        return JS_ThrowInternalError(ctx, "fork failed: %s", strerror(errno));
    }
    if (pid == 0) {
        for (int i = 0; i + 1 < env_n; i += 2) setenv(env_kv[i], env_kv[i + 1], 1);
        if (detach) {
            // Double fork so the app is reparented to init and never becomes our zombie
            setsid();
            if (fork() > 0) _exit(0);
            int nul = open("/dev/null", O_RDWR);
            if (nul >= 0) dup2(nul, 0);
        } else {
            dup2(in_pipe[0], 0);
            dup2(out_pipe[1], 1);
            dup2(err_pipe[1], 2);
            close(in_pipe[0]); close(in_pipe[1]);
            close(out_pipe[0]); close(out_pipe[1]);
            close(err_pipe[0]); close(err_pipe[1]);
        }
        signal(SIGPIPE, SIG_DFL);
        execvp(args[0], args);
        fprintf(stderr, "rocketjs: cannot run %s: %s\n", args[0], strerror(errno));
        _exit(127);
    }

    free_argv(args);
    free_argv(env_kv);
    if (detach) {
        waitpid(pid, NULL, 0);   // the intermediate child exits at once
        return JS_NewInt32(ctx, 0);
    }

    close(in_pipe[0]); close(out_pipe[1]); close(err_pipe[1]);
    memset(p, 0, sizeof(*p));
    p->used = true;
    p->pid = pid;
    p->in_fd = in_pipe[1];
    p->out.fd = out_pipe[0];
    p->err.fd = err_pipe[0];
    fcntl(p->in_fd, F_SETFD, FD_CLOEXEC);
    set_nonblock(p->out.fd);
    set_nonblock(p->err.fd);
    p->out.cb = has_opts ? JS_GetPropertyStr(ctx, opts, "onStdout") : JS_UNDEFINED;
    p->err.cb = has_opts ? JS_GetPropertyStr(ctx, opts, "onStderr") : JS_UNDEFINED;
    p->on_exit = has_opts ? JS_GetPropertyStr(ctx, opts, "onExit") : JS_UNDEFINED;

    // stdin: written in one go and closed. Inputs here are small (a JSON request body).
    JSValue v_in = has_opts ? JS_GetPropertyStr(ctx, opts, "stdin") : JS_UNDEFINED;
    if (JS_IsString(v_in)) {
        size_t len;
        const char *s = JS_ToCStringLen(ctx, &len, v_in);
        size_t off = 0;
        while (s && off < len) {
            ssize_t w = write(p->in_fd, s + off, len - off);
            if (w < 0) { if (errno == EINTR) continue; break; }
            off += (size_t)w;
        }
        if (s) JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v_in);
    close(p->in_fd);
    p->in_fd = -1;
    return JS_NewInt32(ctx, (int32_t)pid);
}

static JSValue p_kill(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    int32_t pid = 0, sig = SIGTERM;
    if (argc > 0) JS_ToInt32(ctx, &pid, argv[0]);
    if (argc > 1) JS_ToInt32(ctx, &sig, argv[1]);
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].used && procs[i].pid == pid && !procs[i].reaped) {
            kill(pid, sig);
            return JS_TRUE;
        }
    }
    return JS_FALSE;   // only processes this app started
}

// ----- files -----

static JSValue f_read(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!path) return JS_NULL;
    FILE *f = fopen(path, "rb");
    JS_FreeCString(ctx, path);
    if (!f) return JS_NULL;
    size_t cap = 65536, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0) break;
        if (len == cap) { cap *= 2; buf = realloc(buf, cap); }
    }
    fclose(f);
    JSValue v = JS_NewStringLen(ctx, buf, len);
    free(buf);
    return v;
}

static int mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(tmp, 0755);
        *p = '/';
    }
    return mkdir(tmp, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static JSValue f_write(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 2) return JS_FALSE;
    const char *path = JS_ToCString(ctx, argv[0]);
    size_t len;
    const char *data = JS_ToCStringLen(ctx, &len, argv[1]);
    bool ok = false;
    if (path && data) {
        FILE *f = fopen(path, "wb");
        if (f) {
            ok = fwrite(data, 1, len, f) == len;
            ok = fclose(f) == 0 && ok;
        }
    }
    if (path) JS_FreeCString(ctx, path);
    if (data) JS_FreeCString(ctx, data);
    return JS_NewBool(ctx, ok);
}

static JSValue f_mkdir(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!path) return JS_FALSE;
    int r = mkdir_p(path);
    JS_FreeCString(ctx, path);
    return JS_NewBool(ctx, r == 0);
}

static JSValue f_exists(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!path) return JS_FALSE;
    struct stat st;
    int r = stat(path, &st);
    JS_FreeCString(ctx, path);
    return JS_NewBool(ctx, r == 0);
}

// mtime(path) -> modification time in ms, or 0 when the file does not exist
static JSValue f_mtime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!path) return JS_NewInt32(ctx, 0);
    struct stat st;
    int r = stat(path, &st);
    JS_FreeCString(ctx, path);
    if (r != 0) return JS_NewInt32(ctx, 0);
#ifdef __APPLE__
    return JS_NewFloat64(ctx, (double)st.st_mtimespec.tv_sec * 1000.0 + st.st_mtimespec.tv_nsec / 1e6);
#else
    return JS_NewFloat64(ctx, (double)st.st_mtim.tv_sec * 1000.0 + st.st_mtim.tv_nsec / 1e6);
#endif
}

static JSValue f_list(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JSValue arr = JS_NewArray(ctx);
    const char *path = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!path) return arr;
    DIR *d = opendir(path);
    JS_FreeCString(ctx, path);
    if (!d) return arr;
    struct dirent *e;
    uint32_t n = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        JS_SetPropertyUint32(ctx, arr, n++, JS_NewString(ctx, e->d_name));
    }
    closedir(d);
    return arr;
}

// ----- system -----

static JSValue log_with(JSContext *ctx, const char *level, int argc, JSValueConst *argv) {
    fprintf(stderr, "[%s]", level);
    for (int i = 0; i < argc; i++) {
        const char *s = JS_ToCString(ctx, argv[i]);
        fprintf(stderr, " %s", s ? s : "?");
        if (s) JS_FreeCString(ctx, s);
    }
    fputc('\n', stderr);
    fflush(stderr);
    return JS_UNDEFINED;
}

static JSValue s_log_info(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return log_with(ctx, "info", argc, argv); }
static JSValue s_log_warn(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return log_with(ctx, "warn", argc, argv); }
static JSValue s_log_error(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) { return log_with(ctx, "error", argc, argv); }

static JSValue s_env(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *k = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    if (!k) return JS_NULL;
    const char *v = getenv(k);
    JS_FreeCString(ctx, k);
    return v ? JS_NewString(ctx, v) : JS_NULL;
}

static JSValue s_exit(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    int32_t code = 0;
    if (argc > 0) JS_ToInt32(ctx, &code, argv[0]);
    RT.exit_code = code;
    RT.running = false;
    return JS_UNDEFINED;
}

static JSValue s_micros(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_NewFloat64(ctx, (double)rt_now_ms() * 1000.0);
}

static const JSCFunctionListEntry proc_funcs[] = {
    JS_CFUNC_DEF("spawn", 2, p_spawn),
    JS_CFUNC_DEF("kill", 2, p_kill),
};
static const JSCFunctionListEntry fs_funcs[] = {
    JS_CFUNC_DEF("readFile", 1, f_read),
    JS_CFUNC_DEF("writeFile", 2, f_write),
    JS_CFUNC_DEF("mkdir", 1, f_mkdir),
    JS_CFUNC_DEF("exists", 1, f_exists),
    JS_CFUNC_DEF("mtime", 1, f_mtime),
    JS_CFUNC_DEF("listDir", 1, f_list),
};
static const JSCFunctionListEntry system_funcs[] = {
    JS_CFUNC_DEF("logInfo", 1, s_log_info),
    JS_CFUNC_DEF("logWarn", 1, s_log_warn),
    JS_CFUNC_DEF("logError", 1, s_log_error),
    JS_CFUNC_DEF("env", 1, s_env),
    JS_CFUNC_DEF("exit", 1, s_exit),
    JS_CFUNC_DEF("micros", 0, s_micros),
};
static const JSCFunctionListEntry global_funcs[] = {
    JS_CFUNC_DEF("setTimeout", 2, js_set_timeout),
    JS_CFUNC_DEF("setInterval", 2, js_set_interval),
    JS_CFUNC_DEF("clearTimeout", 1, js_clear_timer),
    JS_CFUNC_DEF("clearInterval", 1, js_clear_timer),
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

void js_sys_init(JSContext *ctx, JSValue rocket) {
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, o, proc_funcs, COUNT(proc_funcs));
    JS_SetPropertyStr(ctx, rocket, "proc", o);
    o = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, o, fs_funcs, COUNT(fs_funcs));
    JS_SetPropertyStr(ctx, rocket, "fs", o);
    o = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, o, system_funcs, COUNT(system_funcs));
    JS_SetPropertyStr(ctx, rocket, "system", o);

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyFunctionList(ctx, global, global_funcs, COUNT(global_funcs));
    JSValue console = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console, "log", JS_NewCFunction(ctx, s_log_info, "log", 1));
    JS_SetPropertyStr(ctx, console, "warn", JS_NewCFunction(ctx, s_log_warn, "warn", 1));
    JS_SetPropertyStr(ctx, console, "error", JS_NewCFunction(ctx, s_log_error, "error", 1));
    JS_SetPropertyStr(ctx, global, "console", console);
    JS_FreeValue(ctx, global);
    signal(SIGPIPE, SIG_IGN);
}
