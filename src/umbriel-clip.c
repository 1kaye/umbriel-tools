#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int run_cmd(char *const argv[]) {
  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    execvp(argv[0], argv);
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void get_focused_app_id(char *out, size_t out_sz) {
  out[0] = '\0';

  int pipefd[2];
  if (pipe(pipefd) != 0) {
    return;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    return;
  }

  if (pid == 0) {
    close(pipefd[0]);
    if (dup2(pipefd[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    close(pipefd[1]);
    char *const argv[] = {"umbriel", "focused-window", "--json", NULL};
    execvp(argv[0], argv);
    _exit(127);
  }

  close(pipefd[1]);

  char buf[4096];
  size_t total = 0;
  while (total < sizeof(buf) - 1) {
    ssize_t n = read(pipefd[0], buf + total, sizeof(buf) - 1 - total);
    if (n <= 0) {
      break;
    }
    total += (size_t)n;
  }
  buf[total] = '\0';
  close(pipefd[0]);
  waitpid(pid, NULL, 0);

  const char *p = strstr(buf, "\"app_id\"");
  if (!p) {
    return;
  }
  p += 8;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    p++;
  }
  if (*p != ':') {
    return;
  }
  p++;
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
    p++;
  }
  if (*p != '"') {
    return;
  }
  p++;

  size_t i = 0;
  while (*p && *p != '"' && i + 1 < out_sz) {
    if (*p == '\\' && p[1]) {
      p++;
    }
    out[i++] = *p++;
  }
  out[i] = '\0';
}

static bool is_terminal(const char *app_id) {
  static const char *const terminals[] = {
      "foot",
      "footclient",
      "kitty",
      "Alacritty",
      "com.mitchellh.ghostty",
      "org.wezfurlong.wezterm",
  };
  for (size_t i = 0; i < sizeof(terminals) / sizeof(terminals[0]); i++) {
    if (strcmp(app_id, terminals[i]) == 0) {
      return true;
    }
  }
  return false;
}

static void send_passthrough(char *const wtype_argv[]) {
  char *const enter_clip[] = {"umbriel", "msg", "submap", "clip", NULL};
  char *const reset_clip[] = {"umbriel", "msg", "submap", "reset", NULL};
  struct timespec ts = {.tv_sec = 0, .tv_nsec = 20000000L};

  run_cmd(enter_clip);
  run_cmd(wtype_argv);
  nanosleep(&ts, NULL);
  run_cmd(reset_clip);
}

int main(int argc, char *argv[]) {
  if (argc < 2) {
    return 0;
  }

  const char *action = argv[1];
  char app_id[256];
  get_focused_app_id(app_id, sizeof(app_id));
  bool term = is_terminal(app_id);

  if (strcmp(action, "copy") == 0) {
    if (term) {
      char *const cmd[] = {"wtype", "-m",    "logo", "-M", "ctrl", "-M",
                           "shift", "-k",    "c",    "-m", "shift", "-m",
                           "ctrl",  NULL};
      send_passthrough(cmd);
    } else {
      char *const cmd[] = {"wtype", "-m", "logo", "-M", "ctrl",
                           "-k",    "c",  "-m",   "ctrl", NULL};
      send_passthrough(cmd);
    }
  } else if (strcmp(action, "paste") == 0) {
    if (term) {
      char *const cmd[] = {"wtype", "-m",    "logo", "-M", "ctrl", "-M",
                           "shift", "-k",    "v",    "-m", "shift", "-m",
                           "ctrl",  NULL};
      send_passthrough(cmd);
    } else {
      char *const cmd[] = {"wtype", "-m", "logo", "-M", "ctrl",
                           "-k",    "v",  "-m",   "ctrl", NULL};
      send_passthrough(cmd);
    }
  } else if (strcmp(action, "cut") == 0) {
    if (!term) {
      char *const cmd[] = {"wtype", "-m", "logo", "-M", "ctrl",
                           "-k",    "x",  "-m",   "ctrl", NULL};
      send_passthrough(cmd);
    }
  } else if (strcmp(action, "ctrl-c") == 0) {
    if (term) {
      char *const cmd[] = {"wtype", "-M", "ctrl", "-k", "c", "-m", "ctrl", NULL};
      send_passthrough(cmd);
    }
  } else if (strcmp(action, "ctrl-v") == 0) {
    if (term) {
      char *const cmd[] = {"wtype", "-M", "ctrl", "-k", "v", "-m", "ctrl", NULL};
      send_passthrough(cmd);
    }
  }

  return 0;
}
