#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_NETLINK
#define AF_NETLINK 16
#endif
#define NETLINK_KOBJECT_UEVENT_ABI 15
#define I2C_M_RD_ABI 0x0001
#define I2C_RDWR_ABI 0x0707

struct nl_sockaddr_abi {
    uint16_t nl_family;
    uint16_t nl_pad;
    uint32_t nl_pid;
    uint32_t nl_groups;
};

struct i2c_msg_abi {
    uint16_t addr;
    uint16_t flags;
    uint16_t len;
    uint8_t *buf;
};

struct i2c_rdwr_ioctl_data_abi {
    struct i2c_msg_abi *msgs;
    uint32_t nmsgs;
};

struct drm_mode_get_connector_abi {
    uint64_t encoders_ptr;
    uint64_t modes_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint32_t count_modes;
    uint32_t count_props;
    uint32_t count_encoders;
    uint32_t encoder_id;
    uint32_t connector_id;
    uint32_t connector_type;
    uint32_t connector_type_id;
    uint32_t connection;
    uint32_t mm_width;
    uint32_t mm_height;
    uint32_t subpixel;
    uint32_t pad;
};

#define DRM_IOCTL_MODE_GETCONNECTOR_ABI \
    _IOWR('d', 0xA7, struct drm_mode_get_connector_abi)

static int open_slice_path(const uint8_t *path, size_t len, int flags) {
    if (!path || len == 0 || len >= 512) {
        return -EINVAL;
    }
    char buf[512];
    memcpy(buf, path, len);
    buf[len] = '\0';
    int fd = open(buf, flags);
    return (fd < 0) ? -errno : fd;
}

int32_t mw_open_ro(const uint8_t *path, size_t len) {
    return open_slice_path(path, len, O_RDONLY | O_CLOEXEC);
}

int32_t mw_open_rw(const uint8_t *path, size_t len) {
    return open_slice_path(path, len, O_RDWR | O_CLOEXEC);
}

int32_t mw_close(int32_t fd) {
    if (fd < 0) {
        return 0;
    }
    return close(fd);
}

int32_t mw_pread_trimmed(int32_t fd, uint8_t *out, size_t cap) {
    if (fd < 0 || !out || cap == 0) {
        return -EINVAL;
    }
    ssize_t n;
    do {
        n = pread(fd, out, cap, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return -errno;
    }
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
        n--;
    }
    return (int32_t)n;
}

int32_t mw_pread_raw(int32_t fd, uint8_t *out, size_t cap) {
    if (fd < 0 || !out || cap == 0) {
        return -EINVAL;
    }
    ssize_t n;
    do {
        n = pread(fd, out, cap, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return -errno;
    }
    return (int32_t)n;
}

int32_t mw_i2c_read_fd(int32_t fd, uint8_t offset, uint8_t *out, size_t len) {
    if (fd < 0 || !out || len == 0 || len > 128) {
        return -1;
    }
    uint8_t off = offset;
    struct i2c_msg_abi msgs[2] = {
        {.addr = 0x50, .flags = 0, .len = 1, .buf = &off},
        {.addr = 0x50, .flags = I2C_M_RD_ABI, .len = (uint16_t)len, .buf = out},
    };
    struct i2c_rdwr_ioctl_data_abi rdwr = {.msgs = msgs, .nmsgs = 2};

    int rc;
    do {
        rc = ioctl(fd, I2C_RDWR_ABI, &rdwr);
    } while (rc < 0 && errno == EINTR);
    if (rc >= 0) {
        return 1;
    }
    int err = errno;
    if (err == ENODEV || err == EBADF) {
        return -2;
    }
    if (err == EINTR || err == EBUSY || err == EACCES || err == EPERM || err == EAGAIN) {
        return -1;
    }
    return 0;
}

int32_t mw_drm_probe_fd(int32_t fd, uint32_t conn_id) {
    if (fd < 0 || conn_id == 0) {
        return -1;
    }
    struct drm_mode_get_connector_abi req;
    memset(&req, 0, sizeof(req));
    req.connector_id = conn_id;
    int rc;
    do {
        rc = ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR_ABI, &req);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
        return (errno == ENODEV || errno == EBADF) ? -2 : -1;
    }
    return (int32_t)req.connection;
}

int32_t mw_open_uevent_fd(void) {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT_ABI);
    if (fd < 0) {
        return -1;
    }
    struct nl_sockaddr_abi sa;
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = 1;
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int32_t mw_recv_nonblock(int32_t fd, uint8_t *buf, size_t cap) {
    if (fd < 0 || !buf || cap == 0) {
        return -1;
    }
    ssize_t n = recv(fd, buf, cap, MSG_DONTWAIT);
    return (n < 0) ? -errno : (int32_t)n;
}

int32_t mw_open_signalfd(void) {
    signal(SIGPIPE, SIG_IGN);
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        return -1;
    }
    return signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
}

int32_t mw_poll_two(int32_t uevent_fd, int32_t sig_fd, int32_t timeout_ms) {
    struct pollfd fds[2];
    nfds_t n = 0;
    int u_idx = -1;
    int s_idx = -1;

    if (uevent_fd >= 0) {
        u_idx = (int)n;
        fds[n].fd = uevent_fd;
        fds[n].events = POLLIN;
        fds[n].revents = 0;
        n++;
    }
    if (sig_fd >= 0) {
        s_idx = (int)n;
        fds[n].fd = sig_fd;
        fds[n].events = POLLIN;
        fds[n].revents = 0;
        n++;
    }
    if (n == 0) {
        int r = poll(NULL, 0, timeout_ms < 0 ? 2000 : timeout_ms);
        return (r < 0) ? -1 : 0;
    }
    int pr = poll(fds, n, timeout_ms);
    if (pr < 0) {
        return (errno == EINTR) ? 0 : -1;
    }
    if (pr == 0) {
        return 0;
    }
    int32_t bits = 0;
    if (u_idx >= 0 && (fds[u_idx].revents & POLLIN)) {
        bits |= 1;
    }
    if (s_idx >= 0 && (fds[s_idx].revents & POLLIN)) {
        struct signalfd_siginfo si;
        ssize_t ignored = read(sig_fd, &si, sizeof(si));
        (void)ignored;
        bits |= 2;
    }
    return bits;
}

int32_t mw_run_cmd_timeout(const uint8_t *argv_nul, size_t len, int32_t timeout_ms) {
    if (!argv_nul || len == 0 || len > 4096) {
        return -1;
    }
    char copy[4097];
    memcpy(copy, argv_nul, len);
    copy[len] = '\0';

    char *argv[16];
    int argc = 0;
    size_t pos = 0;
    while (pos < len && argc < 15) {
        if (copy[pos] == '\0') {
            pos++;
            continue;
        }
        argv[argc++] = copy + pos;
        while (pos < len && copy[pos] != '\0') {
            pos++;
        }
        pos++;
    }
    if (argc == 0) {
        return -1;
    }
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) {
                close(dn);
            }
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    int status = 0;
#ifdef SYS_pidfd_open
    int pfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (pfd >= 0) {
        struct pollfd pf = {.fd = pfd, .events = POLLIN, .revents = 0};
        int pr;
        do {
            pr = poll(&pf, 1, timeout_ms);
        } while (pr < 0 && errno == EINTR);
        close(pfd);
        if (pr > 0) {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return 124;
    }
#endif
    int waited = 0;
    while (waited < timeout_ms) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        if (r < 0 && errno != EINTR) {
            return -1;
        }
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 5 * 1000 * 1000};
        nanosleep(&ts, NULL);
        waited += 5;
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return 124;
}

void mw_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

int32_t mw_readlink(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    if (!path || len == 0 || len >= 512 || !out || cap == 0) {
        return -EINVAL;
    }
    char buf[512];
    memcpy(buf, path, len);
    buf[len] = '\0';
    ssize_t n = readlink(buf, (char *)out, cap);
    return (n < 0) ? -errno : (int32_t)n;
}

void mw_malloc_trim(void) {
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

int64_t mw_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}
