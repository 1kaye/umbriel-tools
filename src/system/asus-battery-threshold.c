#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define POWER_SUPPLY_DIR "/sys/class/power_supply"

static int parse_threshold(const char *buf, unsigned long *out) {
  if (buf[0] < '0' || buf[0] > '9') {
    return -1;
  }
  char *end = NULL;
  errno = 0;
  unsigned long val = strtoul(buf, &end, 10);
  if (errno != 0 || end == buf || val > 100) {
    return -1;
  }
  while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
    end++;
  }
  if (*end != '\0') {
    return -1;
  }
  *out = val;
  return 0;
}

static int reapply_threshold(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    if (errno == ENOENT || errno == ENOTDIR) {
      return 0;
    }
    fprintf(stderr, "open %s: %s\n", path, strerror(errno));
    return -1;
  }

  char buf[32];
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  int read_err = errno;
  close(fd);

  if (n < 0) {
    /* asus_wmi returns ENODATA before any threshold has been set. */
    if (read_err == ENODATA) {
      return 0;
    }
    fprintf(stderr, "read %s: %s\n", path, strerror(read_err));
    return -1;
  }
  buf[n] = '\0';

  unsigned long val = 0;
  if (parse_threshold(buf, &val) != 0) {
    fprintf(stderr, "invalid threshold in %s: %s\n", path, buf);
    return -1;
  }

  char out[16];
  int len = snprintf(out, sizeof(out), "%lu\n", val);
  if (len <= 0 || (size_t)len >= sizeof(out)) {
    return -1;
  }

  fd = open(path, O_WRONLY);
  if (fd < 0) {
    fprintf(stderr, "open %s for write: %s\n", path, strerror(errno));
    return -1;
  }

  ssize_t w = write(fd, out, (size_t)len);
  int write_err = errno;
  int rc = close(fd);
  if (w != len) {
    fprintf(stderr, "write %s (%lu): %s\n", path, val,
            strerror(w < 0 ? write_err : EIO));
    return -1;
  }
  if (rc != 0) {
    fprintf(stderr, "close %s: %s\n", path, strerror(errno));
    return -1;
  }
  return 0;
}

int main(void) {
  DIR *dir = opendir(POWER_SUPPLY_DIR);
  if (!dir) {
    perror("opendir " POWER_SUPPLY_DIR);
    return 1;
  }

  int status = 0;
  struct dirent *ent;
  while ((ent = readdir(dir)) != NULL) {
    if (ent->d_name[0] == '.') {
      continue;
    }
    char path[320];
    int n = snprintf(path, sizeof(path), "%s/%s/charge_control_end_threshold",
                     POWER_SUPPLY_DIR, ent->d_name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
      continue;
    }
    if (reapply_threshold(path) != 0) {
      status = 1;
    }
  }

  closedir(dir);
  return status;
}
