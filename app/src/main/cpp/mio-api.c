#define _POSIX_SOURCE
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/api-level.h>
#endif

#define MIO_API_VERSION "0.60.1-mio"

#ifndef PREFIX
#define PREFIX "/data/data/com.mio/files/usr"
#endif

#define LISTEN_SOCKET_ADDRESS "com.mio.api://listen"
#define RECEIVER_COMPONENT "com.mio/com.termux.api.TermuxApiReceiver"

static const char *get_prefix(void) {
    const char *env = getenv("PREFIX");
    if (env && env[0] == '/') return env;
    return PREFIX;
}

static unsigned long long get_process_starttime(pid_t pid) {
    char *proc_stat_path = NULL;
    if (asprintf(&proc_stat_path, "/proc/%ld/stat", (long) pid) == -1 || proc_stat_path == NULL) {
        return (unsigned long long) -1;
    }

    FILE *fp = fopen(proc_stat_path, "r");
    free(proc_stat_path);
    if (fp == NULL) {
        return (unsigned long long) -1;
    }

    char buffer[2048];
    if (fgets(buffer, sizeof(buffer), fp) == NULL) {
        fclose(fp);
        return (unsigned long long) -1;
    }
    fclose(fp);

    char *lastBracketIndex = strrchr(buffer, ')');
    if (lastBracketIndex == NULL) return (unsigned long long) -1;

    char state;
    int ppid, pgrp, session, tty_nr, tpgid;
    unsigned flags;
    unsigned long minflt, cminflt, majflt, cmajflt, utime, stime;
    long cutime, cstime, priority, nice, num_threads, itrealvalue;
    unsigned long long starttime = (unsigned long long) -1;

    int parsed = sscanf(lastBracketIndex + 2,
        "%c %d %d %d %d %d %u %lu %lu %lu %lu %lu %lu %ld %ld %ld %ld %ld %ld %llu",
        &state, &ppid, &pgrp, &session, &tty_nr, &tpgid,
        &flags,
        &minflt, &cminflt, &majflt, &cmajflt, &utime, &stime,
        &cutime, &cstime, &priority, &nice, &num_threads, &itrealvalue,
        &starttime);

    return (parsed == 20) ? starttime : (unsigned long long) -1;
}

_Noreturn static void exec_am_broadcast_v2(int argc, char **argv,
                                           pid_t api_server_pid,
                                           uid_t api_server_uid,
                                           unsigned long long api_server_starttime,
                                           const char *input_address_string,
                                           const char *output_address_string) {
    close(STDOUT_FILENO);
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0 && devnull != STDOUT_FILENO) {
        dup2(devnull, STDOUT_FILENO);
        close(devnull);
    }
    close(STDIN_FILENO);

    const int child_pre_argc = 23;
    const int child_post_argc = argc > 1 ? argc - 1 : 0;
    const int child_argc = child_pre_argc + child_post_argc;

    char **child_argv = malloc(sizeof(char *) * (size_t) (child_argc + 1));
    if (child_argv == NULL) {
        perror("malloc failed for am child args");
        exit(1);
    }

    child_argv[0] = "am";
    child_argv[1] = "broadcast";
    child_argv[2] = "--user";
    child_argv[3] = "0";
    child_argv[4] = "-n";
    child_argv[5] = (char *) RECEIVER_COMPONENT;
    child_argv[6] = "--es";
    child_argv[7] = "socket_input";
    child_argv[8] = (char *) output_address_string;
    child_argv[9] = "--es";
    child_argv[10] = "socket_output";
    child_argv[11] = (char *) input_address_string;

    child_argv[12] = "--ei";
    child_argv[13] = "api_server_pid";
    if (asprintf(&child_argv[14], "%ld", (long) api_server_pid) == -1) {
        child_argv[14] = "-1";
    }

    child_argv[15] = "--ei";
    child_argv[16] = "api_server_uid";
    if (asprintf(&child_argv[17], "%ju", (uintmax_t) api_server_uid) == -1) {
        child_argv[17] = "-1";
    }

    child_argv[18] = "--el";
    child_argv[19] = "api_server_starttime";
    if (asprintf(&child_argv[20], "%llu", api_server_starttime) == -1) {
        child_argv[20] = "-1";
    }

    child_argv[21] = "--es";
    child_argv[22] = "api_method";

    if (child_post_argc > 0) {
        memcpy(child_argv + child_pre_argc, argv + 1, (size_t) child_post_argc * sizeof(char *));
    }
    child_argv[child_argc] = NULL;

    char *am_path = NULL;
    if (asprintf(&am_path, "%s/bin/am", get_prefix()) != -1 && am_path != NULL) {
        execv(am_path, child_argv);
    }
    execv(PREFIX "/bin/am", child_argv);

    free(child_argv);
    free(am_path);
    perror("execv(am)");
    exit(1);
}

_Noreturn static void contact_plugin_v2(int argc, char **argv,
                                        pid_t api_server_pid,
                                        uid_t api_server_uid,
                                        unsigned long long api_server_starttime,
                                        const char *input_address_string,
                                        const char *output_address_string) {
    close(STDOUT_FILENO);
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0 && devnull != STDOUT_FILENO) {
        dup2(devnull, STDOUT_FILENO);
        close(devnull);
    }
    close(STDIN_FILENO);

    struct sigaction sigpipe_action = {
        .sa_handler = SIG_IGN,
        .sa_flags = 0
    };
    sigaction(SIGPIPE, &sigpipe_action, NULL);

    int listenfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listenfd != -1) {
        struct sockaddr_un listen_addr = { .sun_family = AF_UNIX };
        size_t listen_len = strlen(LISTEN_SOCKET_ADDRESS);
        memcpy(listen_addr.sun_path + 1, LISTEN_SOCKET_ADDRESS, listen_len);
        if (connect(listenfd, (struct sockaddr *) &listen_addr,
                    (socklen_t) (sizeof(sa_family_t) + listen_len + 1)) == 0) {
            struct ucred cred;
            socklen_t optlen = sizeof(struct ucred);
            if (argc >= 2 &&
                getsockopt(listenfd, SOL_SOCKET, SO_PEERCRED, &cred, &optlen) == 0 &&
                cred.uid == getuid()) {

                const char insock_str[] = "--es socket_input \"";
                const char outsock_str[] = "--es socket_output \"";
                const char api_server_pid_str[] = "--ei api_server_pid ";
                const char api_server_uid_str[] = "--ei api_server_uid ";
                const char api_server_starttime_str[] = "--el api_server_starttime ";
                const char method_str[] = "--es api_method \"";

                char *api_server_pid_temp = NULL;
                const char *api_server_pid_s =
                    (asprintf(&api_server_pid_temp, "%ld", (long) api_server_pid) != -1 && api_server_pid_temp)
                        ? api_server_pid_temp : "-1";

                char *api_server_uid_temp = NULL;
                const char *api_server_uid_s =
                    (asprintf(&api_server_uid_temp, "%ju", (uintmax_t) api_server_uid) != -1 && api_server_uid_temp)
                        ? api_server_uid_temp : "-1";

                char *api_server_st_temp = NULL;
                const char *api_server_st_s =
                    (asprintf(&api_server_st_temp, "%llu", api_server_starttime) != -1 && api_server_st_temp)
                        ? api_server_st_temp : "-1";

                size_t len = 0;
                len += sizeof(insock_str) - 1 + strlen(output_address_string) + 2;
                len += sizeof(outsock_str) - 1 + strlen(input_address_string) + 2;
                len += sizeof(api_server_pid_str) - 1 + strlen(api_server_pid_s) + 1;
                len += sizeof(api_server_uid_str) - 1 + strlen(api_server_uid_s) + 1;
                len += sizeof(api_server_starttime_str) - 1 + strlen(api_server_st_s) + 1;
                len += sizeof(method_str) - 1 + strlen(argv[1]) + 2;
                for (int i = 2; i < argc; i++) {
                    size_t arglen = strlen(argv[i]);
                    len += arglen + 1;
                    if (strcmp(argv[i], "--es") == 0 || strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "--esa") == 0) {
                        len += 2;
                    }
                    for (size_t a = 0; a < arglen; a++) {
                        if (argv[i][a] == '"') {
                            len += 1;
                        }
                    }
                }

                char *buffer = malloc(len + 1);
                if (buffer != NULL && len <= 65535) {
                    size_t offset = 0;

                    memcpy(buffer + offset, insock_str, sizeof(insock_str) - 1);
                    offset += sizeof(insock_str) - 1;
                    memcpy(buffer + offset, output_address_string, strlen(output_address_string));
                    offset += strlen(output_address_string);
                    buffer[offset++] = '"';
                    buffer[offset++] = ' ';

                    memcpy(buffer + offset, outsock_str, sizeof(outsock_str) - 1);
                    offset += sizeof(outsock_str) - 1;
                    memcpy(buffer + offset, input_address_string, strlen(input_address_string));
                    offset += strlen(input_address_string);
                    buffer[offset++] = '"';
                    buffer[offset++] = ' ';

                    memcpy(buffer + offset, api_server_pid_str, sizeof(api_server_pid_str) - 1);
                    offset += sizeof(api_server_pid_str) - 1;
                    memcpy(buffer + offset, api_server_pid_s, strlen(api_server_pid_s));
                    offset += strlen(api_server_pid_s);
                    buffer[offset++] = ' ';

                    memcpy(buffer + offset, api_server_uid_str, sizeof(api_server_uid_str) - 1);
                    offset += sizeof(api_server_uid_str) - 1;
                    memcpy(buffer + offset, api_server_uid_s, strlen(api_server_uid_s));
                    offset += strlen(api_server_uid_s);
                    buffer[offset++] = ' ';

                    memcpy(buffer + offset, api_server_starttime_str, sizeof(api_server_starttime_str) - 1);
                    offset += sizeof(api_server_starttime_str) - 1;
                    memcpy(buffer + offset, api_server_st_s, strlen(api_server_st_s));
                    offset += strlen(api_server_st_s);
                    buffer[offset++] = ' ';

                    memcpy(buffer + offset, method_str, sizeof(method_str) - 1);
                    offset += sizeof(method_str) - 1;
                    memcpy(buffer + offset, argv[1], strlen(argv[1]));
                    offset += strlen(argv[1]);
                    buffer[offset++] = '"';
                    buffer[offset++] = ' ';

                    for (int i = 2; i < argc; i++) {
                        if (strcmp(argv[i], "--es") == 0 || strcmp(argv[i], "-e") == 0 || strcmp(argv[i], "--esa") == 0) {
                            size_t optlen_s = strlen(argv[i]);
                            memcpy(buffer + offset, argv[i], optlen_s);
                            offset += optlen_s;
                            buffer[offset++] = ' ';
                            i++;
                            if (i < argc) {
                                size_t keylen = strlen(argv[i]);
                                memcpy(buffer + offset, argv[i], keylen);
                                offset += keylen;
                                buffer[offset++] = ' ';
                            }
                            i++;
                            if (i < argc) {
                                size_t vallen = strlen(argv[i]);
                                buffer[offset++] = '"';
                                for (size_t a = 0; a < vallen; a++) {
                                    if (argv[i][a] == '"') {
                                        buffer[offset++] = '\\';
                                        buffer[offset++] = '"';
                                    } else {
                                        buffer[offset++] = argv[i][a];
                                    }
                                }
                                buffer[offset++] = '"';
                                buffer[offset++] = ' ';
                            }
                        } else {
                            size_t alen = strlen(argv[i]);
                            memcpy(buffer + offset, argv[i], alen);
                            offset += alen;
                            buffer[offset++] = ' ';
                        }
                    }

                    uint16_t netlen = htons((uint16_t) offset);
                    bool err = false;

                    size_t totransmit = 2;
                    const uint8_t *transmit = (const uint8_t *) &netlen;
                    while (totransmit > 0) {
                        ssize_t r = send(listenfd, transmit, totransmit, 0);
                        if (r <= 0) {
                            err = true;
                            break;
                        }
                        transmit += r;
                        totransmit -= (size_t) r;
                    }

                    if (!err) {
                        totransmit = offset;
                        transmit = (const uint8_t *) buffer;
                        while (totransmit > 0) {
                            ssize_t r = send(listenfd, transmit, totransmit, 0);
                            if (r <= 0) {
                                err = true;
                                break;
                            }
                            transmit += r;
                            totransmit -= (size_t) r;
                        }
                    }

                    if (!err) {
                        char readbuffer[100];
                        ssize_t r;
                        bool first = true;
                        err = true;
                        while ((r = read(listenfd, readbuffer, sizeof(readbuffer) - 1)) > 0) {
                            if (r == 1 && readbuffer[0] == 0 && first) {
                                err = false;
                                break;
                            }
                            readbuffer[r] = '\0';
                            fprintf(stderr, "%s", readbuffer);
                            fflush(stderr);
                            first = false;
                        }
                    }

                    free(buffer);
                    free(api_server_pid_temp);
                    free(api_server_uid_temp);
                    free(api_server_st_temp);
                    close(listenfd);

                    if (!err) {
                        exit(0);
                    }
                    exec_am_broadcast_v2(argc, argv,
                        api_server_pid, api_server_uid, api_server_starttime,
                        input_address_string, output_address_string);
                }

                free(buffer);
                free(api_server_pid_temp);
                free(api_server_uid_temp);
                free(api_server_st_temp);
            }
        }
        close(listenfd);
    }

    exec_am_broadcast_v2(argc, argv,
        api_server_pid, api_server_uid, api_server_starttime,
        input_address_string, output_address_string);
}

_Noreturn static void exec_callback(int fd) {
    char *fds = NULL;
    if (asprintf(&fds, "%d", fd) == -1 || fds == NULL) {
        perror("asprintf");
        exit(1);
    }

    char *cb_path = NULL;
    if (asprintf(&cb_path, "%s/libexec/termux-callback", get_prefix()) == -1 || cb_path == NULL) {
        cb_path = PREFIX "/libexec/termux-callback";
    }

    char *export_to_env = getenv("TERMUX_EXPORT_FD");
    if (export_to_env && strncmp(export_to_env, "true", 4) == 0) {
        setenv("TERMUX_USB_FD", fds, 1);
        execl(cb_path, "termux-callback", (char *) NULL);
    } else {
        execl(cb_path, "termux-callback", fds, (char *) NULL);
    }
    perror("execl(termux-callback)");
    exit(1);
}

static void generate_uuid(char *str, size_t size) {
    snprintf(str, size, "%x%x-%x-%x-%x-%x%x%x",
             arc4random(), arc4random(),
             (uint32_t) getpid(),
             ((arc4random() & 0x0fffU) | 0x4000U),
             (arc4random() % 0x3fffU) + 0x8000U,
             arc4random(), arc4random(), arc4random());
}

static void *transmit_stdin_to_socket(void *arg) {
    int output_server_socket = *((int *) arg);
    struct sockaddr_un remote_addr;
    socklen_t addrlen = sizeof(remote_addr);
    int output_client_socket = accept(output_server_socket,
                                      (struct sockaddr *) &remote_addr,
                                      &addrlen);
    if (output_client_socket < 0) return NULL;

    ssize_t len;
    char buffer[1024];
    while ((len = read(STDIN_FILENO, buffer, sizeof(buffer))) > 0) {
        ssize_t written = 0;
        while (written < len) {
            ssize_t w = write(output_client_socket, buffer + written, (size_t) (len - written));
            if (w <= 0) {
                close(output_client_socket);
                return NULL;
            }
            written += w;
        }
    }
    close(output_client_socket);
    return NULL;
}

static int transmit_socket_to_stdout(int input_socket_fd) {
    ssize_t len;
    char buffer[1024];
    char cbuf[256];
    struct iovec io = { .iov_base = buffer, .iov_len = sizeof(buffer) };
    struct msghdr msg = { 0 };
    int fd = -1;
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof(cbuf);

    while ((len = recvmsg(input_socket_fd, &msg, 0)) > 0) {
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg && cmsg->cmsg_len == CMSG_LEN(sizeof(int))) {
            if (cmsg->cmsg_type == SCM_RIGHTS) {
                memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
            }
        }
        if (fd != -1 && len == 1 && buffer[0] == '@') {
            len = 0;
        }
        ssize_t written = 0;
        while (written < len) {
            ssize_t w = write(STDOUT_FILENO, buffer + written, (size_t) (len - written));
            if (w <= 0) break;
            written += w;
        }
        msg.msg_controllen = sizeof(cbuf);
    }
    if (len < 0) perror("recvmsg()");
    return fd;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: mio-api <Method> [args...]\n");
        return 1;
    }

    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        fprintf(stdout, "%s\n", MIO_API_VERSION);
        fflush(stdout);
        return 0;
    }

    struct sigaction sigchld_action = {
        .sa_handler = SIG_DFL,
        .sa_flags = SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT
    };
    sigaction(SIGCHLD, &sigchld_action, NULL);

    char input_addr_str[100];
    char output_addr_str[100];
    generate_uuid(input_addr_str, sizeof(input_addr_str));
    generate_uuid(output_addr_str, sizeof(output_addr_str));

    struct sockaddr_un input_addr = { .sun_family = AF_UNIX };
    struct sockaddr_un output_addr = { .sun_family = AF_UNIX };
    size_t in_len = strlen(input_addr_str);
    size_t out_len = strlen(output_addr_str);
    memcpy(&input_addr.sun_path[1], input_addr_str, in_len);
    memcpy(&output_addr.sun_path[1], output_addr_str, out_len);

    int input_server_socket = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (input_server_socket == -1) {
        perror("socket()");
        return 1;
    }
    int output_server_socket = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (output_server_socket == -1) {
        perror("socket()");
        close(input_server_socket);
        return 1;
    }

    if (bind(input_server_socket, (struct sockaddr *) &input_addr,
             (socklen_t) (sizeof(sa_family_t) + in_len + 1)) == -1) {
        perror("bind(input)");
        return 1;
    }
    if (bind(output_server_socket, (struct sockaddr *) &output_addr,
             (socklen_t) (sizeof(sa_family_t) + out_len + 1)) == -1) {
        perror("bind(output)");
        return 1;
    }
    if (listen(input_server_socket, 1) == -1 || listen(output_server_socket, 1) == -1) {
        perror("listen()");
        return 1;
    }

    pid_t api_server_pid = getpid();
    uid_t api_server_uid = getuid();
    unsigned long long api_server_starttime = get_process_starttime(api_server_pid);

    pid_t fork_result = fork();
    if (fork_result == -1) {
        perror("fork()");
        return 1;
    } else if (fork_result == 0) {
        contact_plugin_v2(argc, argv,
            api_server_pid, api_server_uid, api_server_starttime,
            input_addr_str, output_addr_str);
    }

    struct sockaddr_un remote_addr;
    socklen_t addrlen = sizeof(remote_addr);
    int input_client_socket = accept(input_server_socket,
                                     (struct sockaddr *) &remote_addr,
                                     &addrlen);
    if (input_client_socket == -1) {
        perror("accept()");
        return 1;
    }

    pthread_t transmit_thread;
    pthread_create(&transmit_thread, NULL, transmit_stdin_to_socket, &output_server_socket);

    int fd = transmit_socket_to_stdout(input_client_socket);
    close(input_client_socket);

    if (fd != -1) {
        exec_callback(fd);
    }

    return 0;
}
