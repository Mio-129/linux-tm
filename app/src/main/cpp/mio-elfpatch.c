#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char OLD_PREFIX[21] = "/data/data/com.termux";
static const char NEW_PREFIX_ELF[21] = "/data/data/com.mio///";
static const char NEW_PREFIX_TXT[18] = "/data/data/com.mio";
static const char OLD_PKG[10] = "com.termux";
static const char NEW_PKG[7] = "com.mio";

enum {
    PREFIX_LEN = 21,
    NEW_TXT_LEN = 18,
    OLD_PKG_LEN = 10,
    NEW_PKG_LEN = 7,
    BUF_CAP = 1048576,
    MAX_TEXT_INMEM = 33554432 /* 32 MiB */
};

static int write_all_at(int fd, const char *data, size_t len, off_t offset) {
    size_t done = 0;
    while (done < len) {
        ssize_t w = pwrite(fd, data + done, len - done, offset + (off_t)done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (size_t)w;
    }
    return 0;
}

static int write_all_fd(int fd, const char *data, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, data + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (size_t)w;
    }
    return 0;
}

static int has_suffix_ci(const char *s, size_t slen, const char *suf) {
    size_t flen = strlen(suf);
    if (slen < flen) return 0;
    const char *p = s + (slen - flen);
    for (size_t i = 0; i < flen; i++) {
        char a = p[i];
        char b = suf[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static int is_binary_like(const char *path) {
    static const char *const exts[] = {
        ".gz", ".tgz", ".xz", ".lzma", ".bz2", ".zip", ".jar", ".apk",
        ".png", ".jpg", ".jpeg", ".gif", ".webp", ".ttf", ".otf",
        ".woff", ".woff2", ".db", ".sqlite", ".pyc", ".a", ".o",
        ".mo", ".ico", ".pdf", ".7z", ".rar", ".zst", ".lz4", NULL
    };
    size_t slen = strlen(path);
    for (size_t i = 0; exts[i] != NULL; i++) {
        if (has_suffix_ci(path, slen, exts[i])) return 1;
    }
    if (strstr(path, ".gz.") != NULL) return 1;
    return 0;
}

static const unsigned char *find_bytes(const unsigned char *hay, size_t hlen,
                                       const char *needle, size_t nlen) {
    if (hlen < nlen || nlen == 0) return NULL;
    size_t limit = hlen - nlen;
    unsigned char first = (unsigned char)needle[0];
    for (size_t i = 0; i <= limit; i++) {
        if (hay[i] == first && memcmp(hay + i, needle, nlen) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

static int patch_elf_fd(int fd, off_t size, const char *path, unsigned char *buf) {
    off_t offset = 0;
    while (offset < size) {
        size_t to_read = BUF_CAP;
        off_t rem = size - offset;
        if (rem < (off_t)to_read) {
            to_read = (size_t)rem;
        }

        size_t got = 0;
        while (got < to_read) {
            ssize_t r = pread(fd, buf + got, to_read - got, offset + (off_t)got);
            if (r < 0) {
                if (errno == EINTR) continue;
                fprintf(stderr, "mio-elfpatch: pread(%s): %s\n", path, strerror(errno));
                return 1;
            }
            if (r == 0) break;
            got += (size_t)r;
        }

        if (got < PREFIX_LEN) break;

        size_t limit = got - PREFIX_LEN;
        for (size_t i = 0; i <= limit; i++) {
            if (buf[i] == '/' && memcmp(buf + i, OLD_PREFIX, PREFIX_LEN) == 0) {
                if (write_all_at(fd, NEW_PREFIX_ELF, PREFIX_LEN, offset + (off_t)i) != 0) {
                    fprintf(stderr, "mio-elfpatch: pwrite(%s): %s\n", path, strerror(errno));
                    return 1;
                }
                i += PREFIX_LEN - 1;
            }
        }

        if (offset + (off_t)got >= size) break;
        offset += (off_t)(got - (PREFIX_LEN - 1));
    }
    return 0;
}

static int patch_file(const char *path, int elf_only, unsigned char *buf) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        fprintf(stderr, "mio-elfpatch: lstat(%s): %s\n", path, strerror(errno));
        return 1;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < (off_t)PREFIX_LEN) {
        return 0;
    }

    if (access(path, W_OK) != 0) {
        if (chmod(path, st.st_mode | S_IWUSR) != 0) {
            fprintf(stderr, "mio-elfpatch: chmod(%s): %s\n", path, strerror(errno));
            return 1;
        }
    }

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "mio-elfpatch: open(%s): %s\n", path, strerror(errno));
        return 1;
    }

    if (elf_only) {
        unsigned char magic[4];
        ssize_t m = pread(fd, magic, 4, 0);
        if (m < 4 || magic[0] != 0x7f || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
            close(fd);
            return 1;
        }
    }

    int rc = patch_elf_fd(fd, st.st_size, path, buf);
    if (close(fd) != 0) {
        fprintf(stderr, "mio-elfpatch: close(%s): %s\n", path, strerror(errno));
        return 1;
    }
    return rc;
}

static int patch_text_file(const char *path, const struct stat *st) {
    if (st->st_size < (off_t)OLD_PKG_LEN || st->st_size > (off_t)MAX_TEXT_INMEM) {
        return 0;
    }
    size_t sz = (size_t)st->st_size;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;

    unsigned char *in = malloc(sz);
    if (!in) {
        close(fd);
        return 1;
    }

    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, in + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(in);
            close(fd);
            return 1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);

    /* Quick exit if com.termux is not present at all */
    if (find_bytes(in, got, OLD_PKG, OLD_PKG_LEN) == NULL) {
        free(in);
        return 0;
    }

    /* Check for NUL bytes (binary file without a known binary extension) */
    if (memchr(in, '\0', got) != NULL) {
        free(in);
        return 0;
    }

    unsigned char *out = malloc(got);
    if (!out) {
        free(in);
        return 1;
    }

    size_t i = 0, o = 0;
    while (i < got) {
        if (i + PREFIX_LEN <= got && in[i] == '/' && memcmp(in + i, OLD_PREFIX, PREFIX_LEN) == 0) {
            memcpy(out + o, NEW_PREFIX_TXT, NEW_TXT_LEN);
            o += NEW_TXT_LEN;
            i += PREFIX_LEN;
        } else if (i + OLD_PKG_LEN <= got && in[i] == 'c' && memcmp(in + i, OLD_PKG, OLD_PKG_LEN) == 0) {
            memcpy(out + o, NEW_PKG, NEW_PKG_LEN);
            o += NEW_PKG_LEN;
            i += OLD_PKG_LEN;
        } else {
            out[o++] = in[i++];
        }
    }
    free(in);

    if (access(path, W_OK) != 0) {
        chmod(path, st->st_mode | S_IWUSR);
    }
    int wfd = open(path, O_WRONLY | O_TRUNC);
    if (wfd < 0) {
        free(out);
        return 1;
    }
    int wrc = write_all_fd(wfd, (const char *)out, o);
    if (close(wfd) != 0) wrc = -1;
    free(out);
    return (wrc == 0) ? 0 : 1;
}

typedef struct {
    int elf_only;
    int fix_perms;
    unsigned long elf_patched;
    unsigned long text_patched;
    unsigned long errors;
    unsigned char *buf;
} TreeCtx;

static void walk_tree(const char *path, TreeCtx *ctx) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        ctx->errors++;
        return;
    }
    if (S_ISLNK(st.st_mode)) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        if (ctx->fix_perms && (st.st_mode & 0755) != 0755) {
            chmod(path, st.st_mode | 0755);
        }
        DIR *dir = opendir(path);
        if (!dir) {
            ctx->errors++;
            return;
        }
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            size_t plen = strlen(path);
            size_t nlen = strlen(de->d_name);
            char *child = malloc(plen + 1 + nlen + 1);
            if (!child) {
                ctx->errors++;
                continue;
            }
            memcpy(child, path, plen);
            child[plen] = '/';
            memcpy(child + plen + 1, de->d_name, nlen + 1);
            walk_tree(child, ctx);
            free(child);
        }
        closedir(dir);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        return;
    }

    if (ctx->fix_perms && (st.st_mode & S_IWUSR) == 0) {
        chmod(path, st.st_mode | S_IWUSR);
        st.st_mode |= S_IWUSR;
    }
    if (st.st_size < (off_t)OLD_PKG_LEN) {
        return;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        ctx->errors++;
        return;
    }
    unsigned char magic[4] = {0, 0, 0, 0};
    ssize_t mr = pread(fd, magic, 4, 0);
    close(fd);

    if (mr == 4 && magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
        if (st.st_size >= (off_t)PREFIX_LEN) {
            if (access(path, W_OK) != 0) chmod(path, st.st_mode | S_IWUSR);
            int rw = open(path, O_RDWR);
            if (rw < 0) {
                ctx->errors++;
                return;
            }
            int prc = patch_elf_fd(rw, st.st_size, path, ctx->buf);
            close(rw);
            if (prc == 0) {
                ctx->elf_patched++;
            } else {
                ctx->errors++;
            }
        }
        return;
    }

    if (ctx->elf_only || is_binary_like(path)) {
        return;
    }

    if (patch_text_file(path, &st) == 0) {
        ctx->text_patched++;
    } else {
        ctx->errors++;
    }
}

/* Fast .deb sniffer: returns 10 if uncompressed data.tar is already com.mio-converted
 * (contains com.mio and zero com.termux in data.tar and uncompressed control.tar),
 * 0 if full check/conversion may be needed, 1 on read error. */
static int sniff_deb(const char *path, unsigned char *buf) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;

    char magic[8];
    if (read(fd, magic, 8) != 8 || memcmp(magic, "!<arch>\n", 8) != 0) {
        close(fd);
        return 0;
    }

    int saw_data_tar = 0;
    int data_has_mio = 0;
    int data_has_termux = 0;
    int ctrl_uncompressed = 0;
    int ctrl_has_termux = 0;

    off_t pos = 8;
    for (;;) {
        char hdr[60];
        ssize_t hr = pread(fd, hdr, 60, pos);
        if (hr != 60) break;
        if (hdr[58] != '`' || hdr[59] != '\n') break;

        char name[17];
        memcpy(name, hdr, 16);
        name[16] = '\0';
        for (int j = 15; j >= 0 && (name[j] == ' ' || name[j] == '/'); j--) {
            name[j] = '\0';
        }

        char size_str[11];
        memcpy(size_str, hdr + 48, 10);
        size_str[10] = '\0';
        long long msize = strtoll(size_str, NULL, 10);
        if (msize < 0) break;

        off_t data_off = pos + 60;
        int is_data_tar = (strcmp(name, "data.tar") == 0);
        int is_ctrl_tar = (strcmp(name, "control.tar") == 0);
        if (is_data_tar) saw_data_tar = 1;
        if (is_ctrl_tar) ctrl_uncompressed = 1;

        if (is_data_tar || is_ctrl_tar) {
            off_t rem = msize;
            off_t off = data_off;
            while (rem > 0) {
                size_t chunk = (rem > (off_t)BUF_CAP) ? (size_t)BUF_CAP : (size_t)rem;
                ssize_t r = pread(fd, buf, chunk, off);
                if (r <= 0) break;
                if (find_bytes(buf, (size_t)r, OLD_PKG, OLD_PKG_LEN) != NULL) {
                    if (is_data_tar) data_has_termux = 1;
                    if (is_ctrl_tar) ctrl_has_termux = 1;
                }
                if (is_data_tar && !data_has_mio &&
                    find_bytes(buf, (size_t)r, NEW_PKG, NEW_PKG_LEN) != NULL) {
                    data_has_mio = 1;
                }
                off += (off_t)r;
                rem -= (off_t)r;
                if (rem > 0 && r > OLD_PKG_LEN) {
                    off -= OLD_PKG_LEN;
                    rem += OLD_PKG_LEN;
                }
            }
        }

        pos = data_off + (off_t)msize + ((msize % 2) ? 1 : 0);
    }

    close(fd);
    if (saw_data_tar && data_has_mio && !data_has_termux &&
        (!ctrl_uncompressed || !ctrl_has_termux) && ctrl_uncompressed) {
        return 10;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mio-elfpatch [-a|--all|--tree|--tree-elf|--deb-sniff] <path>...\n");
        return 2;
    }

    unsigned char *buf = malloc(BUF_CAP);
    if (!buf) {
        fprintf(stderr, "mio-elfpatch: out of memory\n");
        return 1;
    }

    int rc = 0;
    if (strcmp(argv[1], "--tree") == 0 || strcmp(argv[1], "--tree-elf") == 0) {
        if (argc < 3) {
            free(buf);
            fprintf(stderr, "usage: mio-elfpatch %s <dir>...\n", argv[1]);
            return 2;
        }
        TreeCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.elf_only = (strcmp(argv[1], "--tree-elf") == 0) ? 1 : 0;
        ctx.fix_perms = ctx.elf_only ? 0 : 1;
        ctx.buf = buf;
        for (int i = 2; i < argc; i++) {
            walk_tree(argv[i], &ctx);
        }
        if (strcmp(argv[1], "--tree-elf") == 0) {
            printf("%lu\n", ctx.elf_patched);
        }
        rc = (ctx.errors > 0) ? 1 : 0;
    } else if (strcmp(argv[1], "--deb-sniff") == 0) {
        if (argc < 3) {
            free(buf);
            return 2;
        }
        rc = sniff_deb(argv[2], buf);
    } else {
        int elf_only = 1;
        int argi = 1;
        if (argi < argc && (strcmp(argv[argi], "-a") == 0 || strcmp(argv[argi], "--all") == 0)) {
            elf_only = 0;
            argi++;
        }
        if (argi >= argc) {
            free(buf);
            fprintf(stderr, "usage: mio-elfpatch [-a|--all] <file>...\n");
            return 2;
        }
        for (; argi < argc; argi++) {
            if (patch_file(argv[argi], elf_only, buf) != 0) {
                rc = 1;
            }
        }
    }

    free(buf);
    return rc;
}
