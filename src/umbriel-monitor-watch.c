#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_EXT 8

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
  uint32_t connection; /* 1=connected, 2=disconnected, 3=unknown */
  uint32_t mm_width;
  uint32_t mm_height;
  uint32_t subpixel;
  uint32_t pad;
};

#define DRM_IOCTL_MODE_GETCONNECTOR_ABI \
  _IOWR('d', 0xA7, struct drm_mode_get_connector_abi)

typedef struct {
  bool in_use;
  char name[64];       /* e.g. HDMI-A-1 */
  char card_path[64];  /* e.g. /dev/dri/card0 */
  char sys_conn[280];  /* e.g. /sys/class/drm/card0-HDMI-A-1 */
  uint32_t conn_id;
  int i2c_bus;
  uint8_t edid_prefix[16];
  bool has_edid_prefix;
  int miss_count;
  int replug_hits;
  bool ghost_disabled;
} ExtMon;

static ExtMon exts[MAX_EXT];
static volatile sig_atomic_t running = 1;
static int g_uevent_fd = -1;
static const uint8_t EDID_MAGIC[8] = {0x00, 0xff, 0xff, 0xff,
                                      0xff, 0xff, 0xff, 0x00};

static void on_signal(int sig) {
  (void)sig;
  running = 0;
}

static void log_msg(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "[umbriel-monitor-watch] ");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  fflush(stderr);
  va_end(ap);
}

static bool read_text_file(const char *path, char *buf, size_t sz) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  ssize_t n = read(fd, buf, sz - 1);
  close(fd);
  if (n <= 0) return false;
  buf[n] = '\0';
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
    buf[--n] = '\0';
  }
  return true;
}

static bool is_internal_name(const char *name) {
  return strncmp(name, "eDP", 3) == 0 || strncmp(name, "LVDS", 4) == 0 ||
         strncmp(name, "DSI", 3) == 0 || strncmp(name, "Writeback", 9) == 0;
}

/* Spawn command with 3s deadline so a wedged compositor never stalls the loop. */
static int run_cmd(char *const argv[]) {
  pid_t pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    if (g_uevent_fd >= 0) close(g_uevent_fd);
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
      dup2(dn, STDIN_FILENO);
      dup2(dn, STDOUT_FILENO);
      dup2(dn, STDERR_FILENO);
      if (dn > STDERR_FILENO) close(dn);
    }
    execvp(argv[0], argv);
    _exit(127);
  }
  int status = 0;
  for (int i = 0; i < 150; i++) {
    pid_t r = waitpid(pid, &status, WNOHANG);
    if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (r < 0 && errno != EINTR) return -1;
    usleep(20000);
  }
  kill(pid, SIGKILL);
  waitpid(pid, &status, 0);
  return 124;
}

/* Read `len` bytes from I2C EDID EEPROM (addr 0x50) starting at `offset`.
 * Returns 1=ok, 0=wire NACK/absent, -1=indeterminate (EBUSY/EACCES/EINTR). */
static int i2c_read_edid_slice(int bus, uint8_t offset, uint8_t *out, uint16_t len) {
  if (bus < 0) return -1;
  char path[64];
  snprintf(path, sizeof(path), "/dev/i2c-%d", bus);
  int fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    return (errno == EBUSY || errno == EACCES || errno == EPERM || errno == EAGAIN) ? -1 : 0;
  }

  uint8_t off = offset;
  struct i2c_msg_abi msgs[2] = {
      {.addr = 0x50, .flags = 0, .len = 1, .buf = &off},
      {.addr = 0x50, .flags = I2C_M_RD_ABI, .len = len, .buf = out},
  };
  struct i2c_rdwr_ioctl_data_abi rdwr = {.msgs = msgs, .nmsgs = 2};

  int rc;
  do {
    rc = ioctl(fd, I2C_RDWR_ABI, &rdwr);
  } while (rc < 0 && errno == EINTR && running);
  int err = errno;
  close(fd);

  if (rc >= 0) return 1;
  if (err == EINTR || err == EBUSY || err == EACCES || err == EPERM || err == EAGAIN) {
    return -1;
  }
  return 0;
}

static int i2c_probe_edid_header(int bus, uint8_t out[16]) {
  uint8_t buf[16];
  int rc = i2c_read_edid_slice(bus, 0x00, buf, sizeof(buf));
  if (rc != 1) return rc;
  if (memcmp(buf, EDID_MAGIC, sizeof(EDID_MAGIC)) != 0) return 0;
  if (out) memcpy(out, buf, sizeof(buf));
  return 1;
}

/* Fast 4-byte heartbeat checking EDID manufacturer+product ID (offset 0x08..0x0B). */
static int i2c_probe_edid_id(int bus, const uint8_t expected[16]) {
  uint8_t id4[4];
  int rc = i2c_read_edid_slice(bus, 0x08, id4, sizeof(id4));
  if (rc != 1) return rc;
  return (memcmp(id4, expected + 8, 4) == 0) ? 1 : 0;
}

static int drm_probe_connector(const char *card_path, uint32_t conn_id) {
  if (!card_path[0] || conn_id == 0) return -1;
  int fd = open(card_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  struct drm_mode_get_connector_abi req;
  memset(&req, 0, sizeof(req));
  req.connector_id = conn_id;
  int rc;
  do {
    rc = ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR_ABI, &req);
  } while (rc < 0 && errno == EINTR && running);
  close(fd);
  return (rc < 0) ? -1 : (int)req.connection;
}

static bool read_sysfs_edid_prefix(const char *sys_conn, uint8_t out[16]) {
  char path[320];
  snprintf(path, sizeof(path), "%s/edid", sys_conn);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  uint8_t buf[16];
  ssize_t n = read(fd, buf, sizeof(buf));
  close(fd);
  if (n != (ssize_t)sizeof(buf)) return false;
  if (memcmp(buf, EDID_MAGIC, sizeof(EDID_MAGIC)) != 0) return false;
  memcpy(out, buf, sizeof(buf));
  return true;
}

static bool bus_used_by_other(int bus, const ExtMon *self) {
  for (int i = 0; i < MAX_EXT; i++) {
    if (exts[i].in_use && &exts[i] != self && exts[i].i2c_bus == bus) return true;
  }
  return false;
}

/* Match this connector's 16-byte sysfs EDID prefix against /dev/i2c-* buses. */
static void bind_i2c_bus(ExtMon *t) {
  if (!t->has_edid_prefix) return;
  if (t->i2c_bus >= 0) {
    if (i2c_probe_edid_id(t->i2c_bus, t->edid_prefix) == 1) return;
  }
  DIR *d = opendir("/dev");
  if (!d) return;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, "i2c-", 4) != 0) continue;
    int bus = atoi(de->d_name + 4);
    if (bus < 0 || bus_used_by_other(bus, t)) continue;
    uint8_t hdr[16];
    if (i2c_probe_edid_header(bus, hdr) == 1 &&
        memcmp(hdr, t->edid_prefix, sizeof(hdr)) == 0) {
      t->i2c_bus = bus;
      log_msg("bound %s -> /dev/i2c-%d (conn_id=%u)", t->name, bus, t->conn_id);
      break;
    }
  }
  closedir(d);
}

static ExtMon *find_or_add_ext(const char *name) {
  for (int i = 0; i < MAX_EXT; i++) {
    if (exts[i].in_use && strcmp(exts[i].name, name) == 0) return &exts[i];
  }
  for (int i = 0; i < MAX_EXT; i++) {
    if (!exts[i].in_use) {
      memset(&exts[i], 0, sizeof(exts[i]));
      exts[i].in_use = true;
      exts[i].i2c_bus = -1;
      snprintf(exts[i].name, sizeof(exts[i].name), "%s", name);
      return &exts[i];
    }
  }
  return NULL;
}

static void scan_sysfs_connectors(void) {
  DIR *d = opendir("/sys/class/drm");
  if (!d) return;
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, "card", 4) != 0) continue;
    const char *dash = strchr(de->d_name, '-');
    if (!dash || !dash[1]) continue;
    const char *conn_name = dash + 1;
    if (is_internal_name(conn_name)) continue;

    char sys_conn[280];
    snprintf(sys_conn, sizeof(sys_conn), "/sys/class/drm/%.255s", de->d_name);
    char status[32] = "";
    char p_status[320];
    snprintf(p_status, sizeof(p_status), "%s/status", sys_conn);
    if (!read_text_file(p_status, status, sizeof(status))) continue;

    ExtMon *t = find_or_add_ext(conn_name);
    if (!t) continue;
    snprintf(t->sys_conn, sizeof(t->sys_conn), "%s", sys_conn);

    size_t card_len = (size_t)(dash - de->d_name);
    if (card_len < 32) {
      snprintf(t->card_path, sizeof(t->card_path), "/dev/dri/%.*s", (int)card_len, de->d_name);
    }

    char cid_buf[32] = "";
    char p_cid[320];
    snprintf(p_cid, sizeof(p_cid), "%s/connector_id", sys_conn);
    if (read_text_file(p_cid, cid_buf, sizeof(cid_buf))) {
      t->conn_id = (uint32_t)strtoul(cid_buf, NULL, 10);
    }

    if (strcmp(status, "connected") == 0) {
      uint8_t ep[16];
      if (read_sysfs_edid_prefix(sys_conn, ep)) {
        memcpy(t->edid_prefix, ep, sizeof(ep));
        t->has_edid_prefix = true;
        bind_i2c_bus(t);
      }
    }
  }
  closedir(d);
}

static bool sysfs_is_enabled_and_on(const ExtMon *t) {
  char path[320], buf[32];
  snprintf(path, sizeof(path), "%s/enabled", t->sys_conn);
  if (!read_text_file(path, buf, sizeof(buf)) || strcmp(buf, "enabled") != 0) {
    return false;
  }
  snprintf(path, sizeof(path), "%s/dpms", t->sys_conn);
  if (read_text_file(path, buf, sizeof(buf)) && strcmp(buf, "On") != 0) {
    return false;
  }
  return true;
}

static bool sysfs_is_connected(const ExtMon *t) {
  char path[320], buf[32];
  snprintf(path, sizeof(path), "%s/status", t->sys_conn);
  return read_text_file(path, buf, sizeof(buf)) && strcmp(buf, "connected") == 0;
}

static void disable_ghost_output(ExtMon *t) {
  log_msg("ghost disconnect confirmed on %s (i2c-%d NACK) — probing DRM & disabling via config",
          t->name, t->i2c_bus);
  /* Wake nvidia-drm first; if it notices the disconnect natively, let Umbriel handle it. */
  int drm = drm_probe_connector(t->card_path, t->conn_id);
  usleep(150000);
  if (drm == 2 && !sysfs_is_enabled_and_on(t)) {
    log_msg("%s cleared natively by DRM probe", t->name);
    t->miss_count = 0;
    return;
  }

  /* Clean up wl-mirror or temporary mirror position override if any. */
  char *pk[] = {"pkill", "-x", "wl-mirror", NULL};
  run_cmd(pk);
  char pos_key[128], en_key[128];
  snprintf(pos_key, sizeof(pos_key), "output.%s.position", t->name);
  snprintf(en_key, sizeof(en_key), "output.%s.enabled", t->name);
  char *unset_pos[] = {"umbriel", "config", "unset", pos_key, NULL};
  run_cmd(unset_pos);

  /* Use runtime config override (not `output-disable`, which gets stuck in output-management on NVIDIA replug). */
  char *dis[] = {"umbriel", "config", "set", en_key, "false", NULL};
  int rc = run_cmd(dis);
  log_msg("umbriel config set %s false -> rc=%d", en_key, rc);
  t->ghost_disabled = true;
  t->miss_count = 0;
  t->replug_hits = 0;
}

static void reenable_output(ExtMon *t) {
  log_msg("replug detected on %s — re-enabling via config unset", t->name);
  drm_probe_connector(t->card_path, t->conn_id);
  char en_key[128];
  snprintf(en_key, sizeof(en_key), "output.%s.enabled", t->name);

  char *unset_en[] = {"umbriel", "config", "unset", en_key, NULL};
  int rc = run_cmd(unset_en);
  usleep(250000);

  /* If Umbriel still kept it off (e.g. stale output-management state), pulse config false -> unset to force modeset. */
  if (!sysfs_is_enabled_and_on(t)) {
    char *dis[] = {"umbriel", "config", "set", en_key, "false", NULL};
    run_cmd(dis);
    usleep(150000);
    rc = run_cmd(unset_en);
    usleep(250000);
  }

  if (sysfs_is_enabled_and_on(t)) {
    log_msg("%s enabled and active (rc=%d)", t->name, rc);
    t->ghost_disabled = false;
    t->miss_count = 0;
    t->replug_hits = 0;
  } else {
    log_msg("%s still off after re-enable attempt (rc=%d) — will retry", t->name, rc);
    t->replug_hits = 0;
  }
}

static int open_drm_uevent_socket(void) {
  int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT_ABI);
  if (fd < 0) return -1;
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

static bool drain_drm_uevents(int fd) {
  bool saw_drm = false;
  char buf[4096];
  while (true) {
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
    if (n <= 0) break;
    buf[n] = '\0';
    for (ssize_t i = 0; i < n; ) {
      const char *part = buf + i;
      if (strcmp(part, "SUBSYSTEM=drm") == 0 || strstr(part, "HOTPLUG=1") != NULL) {
        saw_drm = true;
      }
      i += (ssize_t)strlen(part) + 1;
    }
  }
  return saw_drm;
}

static int run_probe_cli(void) {
  scan_sysfs_connectors();
  int count = 0;
  for (int i = 0; i < MAX_EXT; i++) {
    ExtMon *t = &exts[i];
    if (!t->in_use) continue;
    count++;
    int drm = drm_probe_connector(t->card_path, t->conn_id);
    int i2c = (t->i2c_bus >= 0 && t->has_edid_prefix)
                  ? i2c_probe_edid_id(t->i2c_bus, t->edid_prefix)
                  : -1;
    printf("%s card=%s conn_id=%u sysfs_conn=%d enabled_on=%d i2c_bus=%d i2c_edid=%d drm_conn=%d\n",
           t->name, t->card_path, t->conn_id, sysfs_is_connected(t) ? 1 : 0,
           sysfs_is_enabled_and_on(t) ? 1 : 0, t->i2c_bus, i2c, drm);
  }
  if (count == 0) printf("no external DRM connectors found\n");
  return 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "--probe") == 0) {
    return run_probe_cli();
  }

  signal(SIGTERM, on_signal);
  signal(SIGINT, on_signal);
  signal(SIGPIPE, SIG_IGN);

  g_uevent_fd = open_drm_uevent_socket();
  scan_sysfs_connectors();
  log_msg("started (uevent_fd=%d)", g_uevent_fd);

  int burst_ticks = 0;

  while (running) {
    bool any_active = false;
    bool any_ghost = false;
    bool need_fast = (burst_ticks > 0);

    for (int i = 0; i < MAX_EXT; i++) {
      ExtMon *t = &exts[i];
      if (!t->in_use) continue;

      if (t->ghost_disabled) {
        any_ghost = true;
        /* If Umbriel already re-enabled it on its own, clear ghost flag. */
        if (sysfs_is_enabled_and_on(t)) {
          t->ghost_disabled = false;
          t->replug_hits = 0;
          t->miss_count = 0;
          continue;
        }
        int hit = 0;
        int drm = drm_probe_connector(t->card_path, t->conn_id);
        if (t->i2c_bus >= 0) {
          uint8_t hdr[16];
          if (i2c_probe_edid_header(t->i2c_bus, hdr) == 1 && drm == 1) {
            memcpy(t->edid_prefix, hdr, sizeof(hdr));
            t->has_edid_prefix = true;
            hit = 1;
          }
        } else if (drm == 1) {
          hit = 1;
        }

        if (hit) {
          t->replug_hits++;
          need_fast = true;
          if (t->replug_hits >= 2) {
            reenable_output(t);
          }
        } else {
          t->replug_hits = 0;
        }
        continue;
      }

      if (!sysfs_is_enabled_and_on(t)) {
        /* Self-heal: if physically connected (DRM + EDID ACK) after a uevent but left disabled, re-enable it. */
        if (burst_ticks > 0 && sysfs_is_connected(t) && t->i2c_bus >= 0) {
          uint8_t hdr[16];
          if (i2c_probe_edid_header(t->i2c_bus, hdr) == 1 &&
              drm_probe_connector(t->card_path, t->conn_id) == 1) {
            t->ghost_disabled = true;
            t->replug_hits = 1;
            need_fast = true;
            continue;
          }
        }
        t->miss_count = 0;
        continue;
      }

      any_active = true;
      if (t->i2c_bus < 0) {
        scan_sysfs_connectors();
      }

      int alive = -1;
      if (t->i2c_bus >= 0 && t->has_edid_prefix) {
        alive = i2c_probe_edid_id(t->i2c_bus, t->edid_prefix);
      } else if (burst_ticks > 0) {
        int drm = drm_probe_connector(t->card_path, t->conn_id);
        if (drm == 2) alive = 0;
        else if (drm == 1) alive = 1;
      }

      if (alive == 1) {
        t->miss_count = 0;
      } else if (alive == 0) {
        t->miss_count++;
        need_fast = true;
        if (t->miss_count >= 3) {
          disable_ghost_output(t);
          any_ghost = true;
        }
      }
      /* alive == -1 (EBUSY/EACCES/indeterminate): leave miss_count unchanged. */
    }

    if (burst_ticks > 0) burst_ticks--;

    /* 0% CPU infinite sleep when no external monitor is active or ghost-disabled. */
    int timeout_ms = -1;
    if (need_fast) timeout_ms = 250;
    else if (any_ghost) timeout_ms = 1500;
    else if (any_active) timeout_ms = 2000;

    if (g_uevent_fd >= 0) {
      struct pollfd pf = {.fd = g_uevent_fd, .events = POLLIN, .revents = 0};
      int pr = poll(&pf, 1, timeout_ms);
      if (pr > 0 && (pf.revents & POLLIN)) {
        if (drain_drm_uevents(g_uevent_fd)) {
          scan_sysfs_connectors();
          burst_ticks = 6;
        }
      }
    } else {
      poll(NULL, 0, timeout_ms < 0 ? 2000 : timeout_ms);
    }
  }

  if (g_uevent_fd >= 0) close(g_uevent_fd);
  log_msg("stopped");
  return 0;
}
