#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define MIO_AM_VERSION "1.5.0-mio"
#define DEFAULT_AM_SOCKET "/data/data/com.mio/files/apps/com.mio/termux-am/am.sock"

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static bool sb_grow(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return true;
    size_t ncap = sb->cap ? sb->cap : 256;
    while (ncap < sb->len + extra + 1) {
        if (ncap > ((size_t)-1) / 2) return false;
        ncap *= 2;
    }
    char *p = (char *)realloc(sb->data, ncap);
    if (!p) return false;
    sb->data = p;
    sb->cap = ncap;
    return true;
}

static bool sb_append_n(StrBuf *sb, const char *s, size_t n) {
    if (!sb_grow(sb, n)) return false;
    if (n > 0) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

static bool sb_append_c(StrBuf *sb, char c) {
    return sb_append_n(sb, &c, 1);
}

static const char *base_name(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool append_rewritten_arg_quoted(StrBuf *sb, const char *arg, StrBuf *scratch) {
    scratch->len = 0;
    if (strcmp(arg, "com.termux") == 0) {
        if (!sb_append_n(scratch, "com.mio", 7)) return false;
    } else if (strncmp(arg, "com.termux/com.termux.app.", 26) == 0) {
        if (!sb_append_n(scratch, "com.mio/com.termux.app.", 23)) return false;
        if (!sb_append_n(scratch, arg + 26, strlen(arg + 26))) return false;
    } else if (strncmp(arg, "com.termux.app.", 15) == 0) {
        if (!sb_append_n(scratch, "com.mio.app.", 12)) return false;
        if (!sb_append_n(scratch, arg + 15, strlen(arg + 15))) return false;
    } else if (strncmp(arg, "com.termux.service_", 19) == 0) {
        if (!sb_append_n(scratch, "com.mio.service_", 16)) return false;
        if (!sb_append_n(scratch, arg + 19, strlen(arg + 19))) return false;
    } else if (strcmp(arg, "com.termux.fileprovider") == 0 || strcmp(arg, "com.termux.files") == 0) {
        if (!sb_append_n(scratch, "com.mio.files", 13)) return false;
    } else if (strncmp(arg, "content://com.termux.fileprovider/", 34) == 0) {
        if (!sb_append_n(scratch, "content://com.mio.files/", 24)) return false;
        if (!sb_append_n(scratch, arg + 34, strlen(arg + 34))) return false;
    } else if (strncmp(arg, "content://com.termux.files/", 27) == 0) {
        if (!sb_append_n(scratch, "content://com.mio.files/", 24)) return false;
        if (!sb_append_n(scratch, arg + 27, strlen(arg + 27))) return false;
    } else {
        if (!sb_append_n(scratch, arg, strlen(arg))) return false;
    }

    if (!sb_append_c(sb, '\'')) return false;
    for (size_t i = 0; i < scratch->len; i++) {
        char c = scratch->data[i];
        if (c == '\'') {
            if (!sb_append_n(sb, "'\\''", 4)) return false;
        } else {
            if (!sb_append_c(sb, c)) return false;
        }
    }
    return sb_append_c(sb, '\'');
}

static bool write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static int exec_system_am_fallback(int argc, char **argv) {
    unsetenv("LD_PRELOAD");
    unsetenv("LD_LIBRARY_PATH");
    setenv("PATH", "/system/bin:/system/xbin", 1);
    char **args = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!args) return 1;
    args[0] = (char *)"/system/bin/am";
    for (int i = 1; i < argc; i++) {
        args[i] = argv[i];
    }
    args[argc] = NULL;
    execv("/system/bin/am", args);
    perror("mio-am: /system/bin/am");
    free(args);
    return 127;
}

static int run_via_socket(const char *cmd_str, size_t cmd_len, int *out_exit_code) {
    const char *sock_path = getenv("TERMUX_AM_SOCKET");
    if (!sock_path || !sock_path[0]) sock_path = DEFAULT_AM_SOCKET;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    if (!write_all(fd, cmd_str, cmd_len + 1)) {
        close(fd);
        return -1;
    }

    StrBuf resp = {0};
    char tmp[4096];
    for (;;) {
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) continue;
            free(resp.data);
            close(fd);
            return -1;
        }
        if (n == 0) break;
        if (!sb_append_n(&resp, tmp, (size_t)n)) {
            free(resp.data);
            close(fd);
            return -1;
        }
    }
    close(fd);

    if (!resp.data || resp.len == 0) {
        free(resp.data);
        return -1;
    }

    size_t p1 = 0;
    while (p1 < resp.len && resp.data[p1] != '\0') p1++;
    int exit_code = atoi(resp.data);

    size_t p2 = (p1 < resp.len) ? p1 + 1 : resp.len;
    size_t out_start = p2;
    while (p2 < resp.len && resp.data[p2] != '\0') p2++;
    if (p2 > out_start) {
        fwrite(resp.data + out_start, 1, p2 - out_start, stdout);
        fflush(stdout);
    }

    size_t err_start = (p2 < resp.len) ? p2 + 1 : resp.len;
    if (resp.len > err_start) {
        size_t err_len = resp.len - err_start;
        while (err_len > 0 && resp.data[err_start + err_len - 1] == '\0') err_len--;
        if (err_len > 0) {
            fwrite(resp.data + err_start, 1, err_len, stderr);
            fflush(stderr);
        }
    }

    free(resp.data);
    *out_exit_code = exit_code;
    return 0;
}

int main(int argc, char **argv) {
    const char *prog = base_name(argc > 0 ? argv[0] : "mio-am");
    bool is_socket_cmd = strcmp(prog, "termux-am-socket") == 0;
    bool is_termux_am = strcmp(prog, "termux-am") == 0;

    if (is_socket_cmd) {
        if (argc != 2) {
            fprintf(stderr, "Usage: termux-am-socket <command_string>\n");
            return 1;
        }
        int code = 1;
        if (run_via_socket(argv[1], strlen(argv[1]), &code) != 0) {
            perror("termux-am-socket");
            return 1;
        }
        return code;
    }

    if (is_termux_am && argc == 2) {
        if (strcmp(argv[1], "--version") == 0) {
            printf("%s\n", MIO_AM_VERSION);
            return 0;
        }
        if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
            printf("mio-am (%s): fast TermuxAm socket client for com.mio\n", MIO_AM_VERSION);
            return 0;
        }
    }

    const char *enabled = getenv("TERMUX_APP__AM_SOCKET_SERVER_ENABLED");
    if (enabled && strcmp(enabled, "false") == 0) {
        return exec_system_am_fallback(argc, argv);
    }

    StrBuf cmd = {0};
    StrBuf scratch = {0};
    bool send_empty = (is_termux_am && argc == 2 && strcmp(argv[1], "--am-help") == 0) || argc < 2;
    if (send_empty) {
        if (!sb_append_n(&cmd, "", 0)) return 1;
    } else {
        for (int i = 1; i < argc; i++) {
            if (i > 1 && !sb_append_c(&cmd, ' ')) {
                free(cmd.data);
                free(scratch.data);
                return 1;
            }
            if (!append_rewritten_arg_quoted(&cmd, argv[i], &scratch)) {
                free(cmd.data);
                free(scratch.data);
                return 1;
            }
        }
    }

    int code = 1;
    int rc = run_via_socket(cmd.data ? cmd.data : "", cmd.len, &code);
    free(cmd.data);
    free(scratch.data);
    if (rc == 0) return code;

    return exec_system_am_fallback(argc, argv);
}
