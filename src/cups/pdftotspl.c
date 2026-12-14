#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static bool starts_with_n(const char *s, size_t len, const char *prefix) {
  size_t plen = strlen(prefix);
  return len >= plen && strncmp(s, prefix, plen) == 0;
}

static const char *map_ipp_pagesize(const char *val, size_t len) {
  if (starts_with_n(val, len, "om_small-photo_100x150mm")) {
    return "PageSize=w283h425";
  }
  if (starts_with_n(val, len, "na_index-4x6")) {
    return "PageSize=w288h432";
  }
  if (starts_with_n(val, len, "oe_square-photo_4x4in")) {
    return "PageSize=w288h288";
  }
  if (starts_with_n(val, len, "custom_99.84x99.84mm")) {
    return "PageSize=w283h283";
  }
  return NULL;
}

static bool is_bogus_pagesize(const char *val, size_t len) {
  if ((len == 2 && strncmp(val, "A4", 2) == 0) ||
      (len == 6 && strncmp(val, "Letter", 6) == 0) ||
      (len == 5 && strncmp(val, "Legal", 5) == 0)) {
    return true;
  }
  if (len > 7 && strncmp(val, "Custom.", 7) == 0) {
    char tmp[64];
    size_t n = len - 7;
    if (n >= sizeof(tmp)) {
      n = sizeof(tmp) - 1;
    }
    memcpy(tmp, val + 7, n);
    tmp[n] = '\0';
    char *end = NULL;
    double w = strtod(tmp, &end);
    if (end && *end == 'x' && w > 295.0) {
      return true;
    }
  }
  return false;
}

static bool get_pdf_page_size(const char *path, double *pw, double *ph) {
  int pfd[2];
  if (pipe(pfd) != 0) {
    return false;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]);
    close(pfd[1]);
    return false;
  }

  if (pid == 0) {
    close(pfd[0]);
    if (dup2(pfd[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    close(pfd[1]);
    char *const argv[] = {"pdfinfo", (char *)path, NULL};
    execvp(argv[0], argv);
    _exit(127);
  }

  close(pfd[1]);

  char buf[4096];
  size_t total = 0;
  while (total < sizeof(buf) - 1) {
    ssize_t n = read(pfd[0], buf + total, sizeof(buf) - 1 - total);
    if (n <= 0) {
      break;
    }
    total += (size_t)n;
  }
  buf[total] = '\0';
  close(pfd[0]);
  waitpid(pid, NULL, 0);

  const char *p = strstr(buf, "Page size:");
  if (!p) {
    return false;
  }
  p += 10;
  while (*p == ' ' || *p == '\t') {
    p++;
  }
  double w = 0.0, h = 0.0;
  if (sscanf(p, "%lf x %lf", &w, &h) == 2 && w > 0.0 && h > 0.0) {
    *pw = w;
    *ph = h;
    return true;
  }
  return false;
}

static int wait_child(pid_t pid) {
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return 1;
    }
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return 1;
}

static void append_token(char *dst, size_t *out_len, const char *tok,
                         size_t tok_len) {
  if (*out_len > 0) {
    dst[(*out_len)++] = ' ';
  }
  memcpy(dst + *out_len, tok, tok_len);
  *out_len += tok_len;
}

int main(int argc, char *argv[]) {
  if (argc < 6) {
    fputs("Usage: pdftotspl job-id user title copies options [file]\n", stderr);
    return 1;
  }

  char *job_id = argv[1];
  char *user = argv[2];
  char *title = argv[3];
  char *copies = argv[4];
  const char *orig_opts = argv[5];
  const char *input = (argc >= 7 && argv[6][0] != '\0') ? argv[6] : NULL;

  char tmp_path[256] = {0};
  if (!input) {
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !tmpdir[0]) {
      tmpdir = "/tmp";
    }
    snprintf(tmp_path, sizeof(tmp_path), "%s/pdftotspl.XXXXXX", tmpdir);
    int fd = mkstemp(tmp_path);
    if (fd < 0) {
      perror("mkstemp");
      return 1;
    }
    char io_buf[8192];
    ssize_t n;
    while ((n = read(STDIN_FILENO, io_buf, sizeof(io_buf))) > 0) {
      ssize_t off = 0;
      while (off < n) {
        ssize_t w = write(fd, io_buf + off, (size_t)(n - off));
        if (w < 0) {
          close(fd);
          unlink(tmp_path);
          return 1;
        }
        off += w;
      }
    }
    close(fd);
    input = tmp_path;
  }

  size_t opts_cap = strlen(orig_opts) + 128;
  char *clean_opts = malloc(opts_cap);
  if (!clean_opts) {
    if (tmp_path[0]) {
      unlink(tmp_path);
    }
    return 1;
  }

  bool need_fix = false;
  bool has_res = false;
  size_t out_len = 0;
  const char *p = orig_opts;
  while (*p) {
    while (*p && isspace((unsigned char)*p)) {
      p++;
    }
    if (!*p) {
      break;
    }
    const char *start = p;
    while (*p && !isspace((unsigned char)*p)) {
      p++;
    }
    size_t tok_len = (size_t)(p - start);

    if (tok_len > 9 && strncmp(start, "PageSize=", 9) == 0) {
      const char *mapped = map_ipp_pagesize(start + 9, tok_len - 9);
      if (mapped) {
        append_token(clean_opts, &out_len, mapped, strlen(mapped));
        continue;
      }
      if (is_bogus_pagesize(start + 9, tok_len - 9)) {
        need_fix = true;
        continue;
      }
    } else if (tok_len > 6 && strncmp(start, "media=", 6) == 0) {
      const char *mapped = map_ipp_pagesize(start + 6, tok_len - 6);
      if (mapped) {
        append_token(clean_opts, &out_len, mapped, strlen(mapped));
        continue;
      }
      if (is_bogus_pagesize(start + 6, tok_len - 6)) {
        need_fix = true;
        continue;
      }
    } else if (tok_len == 17 && strncmp(start, "Resolution=300dpi", 17) == 0) {
      const char *res203 = "Resolution=203dpi";
      append_token(clean_opts, &out_len, res203, strlen(res203));
      has_res = true;
      continue;
    } else if (tok_len == 17 && strncmp(start, "Resolution=203dpi", 17) == 0) {
      has_res = true;
    }

    append_token(clean_opts, &out_len, start, tok_len);
  }
  clean_opts[out_len] = '\0';

  if (!has_res) {
    const char *res203 = "Resolution=203dpi";
    append_token(clean_opts, &out_len, res203, strlen(res203));
    clean_opts[out_len] = '\0';
  }

  if (need_fix) {
    double pw = 0.0, ph = 0.0;
    if (get_pdf_page_size(input, &pw, &ph) && pw <= 295.0) {
      const char *append = NULL;
      if (ph <= 320.0) {
        append = "PageSize=w283h283";
      } else if (ph >= 380.0 && ph <= 450.0) {
        append = "PageSize=w283h425";
      }
      if (append) {
        append_token(clean_opts, &out_len, append, strlen(append));
        clean_opts[out_len] = '\0';
      }
    }
  }

  int p1[2], p2[2];
  if (pipe(p1) != 0) {
    free(clean_opts);
    if (tmp_path[0]) {
      unlink(tmp_path);
    }
    return 1;
  }
  if (pipe(p2) != 0) {
    close(p1[0]);
    close(p1[1]);
    free(clean_opts);
    if (tmp_path[0]) {
      unlink(tmp_path);
    }
    return 1;
  }

  pid_t pid1 = fork();
  if (pid1 == 0) {
    close(p1[0]);
    close(p2[0]);
    close(p2[1]);
    if (dup2(p1[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    close(p1[1]);
    char *const a1[] = {"/usr/lib/cups/filter/pdftopdf", job_id, user, title,
                        copies, clean_opts, (char *)input, NULL};
    execv(a1[0], a1);
    _exit(127);
  }

  pid_t pid2 = fork();
  if (pid2 == 0) {
    close(p1[1]);
    close(p2[0]);
    if (dup2(p1[0], STDIN_FILENO) < 0 || dup2(p2[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    close(p1[0]);
    close(p2[1]);
    char *const a2[] = {"/usr/lib/cups/filter/gstoraster", job_id, user, title,
                        copies, clean_opts, NULL};
    execv(a2[0], a2);
    _exit(127);
  }

  pid_t pid3 = fork();
  if (pid3 == 0) {
    close(p1[0]);
    close(p1[1]);
    close(p2[1]);
    if (dup2(p2[0], STDIN_FILENO) < 0) {
      _exit(127);
    }
    close(p2[0]);
    char *const a3[] = {"/usr/lib/cups/filter/rastertotspl", job_id, user,
                        title, copies, clean_opts, NULL};
    execv(a3[0], a3);
    _exit(127);
  }

  close(p1[0]);
  close(p1[1]);
  close(p2[0]);
  close(p2[1]);

  int rc1 = (pid1 > 0) ? wait_child(pid1) : 1;
  int rc2 = (pid2 > 0) ? wait_child(pid2) : 1;
  int rc3 = (pid3 > 0) ? wait_child(pid3) : 1;

  free(clean_opts);
  if (tmp_path[0]) {
    unlink(tmp_path);
  }

  return (rc1 != 0 || rc2 != 0 || rc3 != 0) ? 1 : 0;
}
