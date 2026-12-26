#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "editor.h"
#include "keys.h"
#include "util.h"

static struct termios saved_termios;
static bool terminal_active;
static int signal_pipe[2];

static void write_all(const char *data, size_t len) {
  while (len > 0) {
    ssize_t n = write(STDOUT_FILENO, data, len);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN) {
        struct pollfd fd = {STDOUT_FILENO, POLLOUT, 0};
        poll(&fd, 1, -1);
        continue;
      }
      return;
    }
    data += n;
    len -= (size_t)n;
  }
}

static void write_text(const char *text) { write_all(text, strlen(text)); }

/// Puts the terminal into raw mode on the alternate screen, with bracketed
/// paste on. Signals stay on, so Ctrl-C arrives as SIGINT.
static void terminal_enter(void) {
  tcgetattr(STDIN_FILENO, &saved_termios);
  struct termios raw = saved_termios;
  raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IGNCR);
  raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ECHONL);
  raw.c_cc[VMIN] = 1;
  raw.c_cc[VTIME] = 0;
  tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  write_text("\x1b[?1049h\x1b[?2004h");
  terminal_active = true;
}

static void terminal_leave(void) {
  if (!terminal_active) return;
  terminal_active = false;
  write_text("\x1b[?2004l\x1b[?1049l\x1b[?25h");
  tcsetattr(STDIN_FILENO, TCSANOW, &saved_termios);
}

static void on_signal(int signal) {
  int saved = errno;
  char c = signal == SIGINT ? 'i' : 'w';
  ssize_t ignored = write(signal_pipe[1], &c, 1);
  (void)ignored;
  errno = saved;
}

static long long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static Editor *editor;
static Str output;

static void draw(void) {
  struct winsize size;
  int rows = 24, cols = 80;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_row > 0 &&
      size.ws_col > 0) {
    rows = size.ws_row;
    cols = size.ws_col;
  }
  editor_render(editor, &output, rows, cols);
}

static void flush(void) {
  if (output.len) write_all(output.data, output.len);
  str_clear(&output);
}

static void finish(void) {
  flush();
  terminal_leave();
  exit(0);
}

// Gives up on a request to the shared register after a while, such as when
// uim runs outside fm-ee2e and nothing answers.
#define REGISTER_TIMEOUT_MS 2000
// How long a lone Esc waits for trailing escape-sequence bytes.
#define ESC_TIMEOUT_MS 50
static bool timer_active;
static long long timer_deadline;
static int timer_request = -1;

static void watch_register(void) {
  if (!editor_waiting_for_register(editor) &&
      editor_shared_register(editor) >= 0) {
    timer_active = false;
    return;
  }
  if (timer_active && timer_request == editor_register_request(editor)) return;
  timer_request = editor_register_request(editor);
  timer_deadline = now_ms() + REGISTER_TIMEOUT_MS;
  timer_active = true;
}

int main(int argc, char **argv) {
  if (argc > 2) {
    fputs("usage: uim [file]\n", stderr);
    return 2;
  }
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    fputs("uim: input and output must be a terminal\n", stderr);
    return 1;
  }

  char *message = NULL;
  editor = editor_new(argc == 2 ? argv[1] : NULL, &message);
  if (!editor) {
    fprintf(stderr, "uim: %s\n", message);
    free(message);
    return 1;
  }

  if (pipe(signal_pipe) != 0) {
    perror("uim");
    return 1;
  }
  for (int i = 0; i < 2; i++) {
    fcntl(signal_pipe[i], F_SETFL, fcntl(signal_pipe[i], F_GETFL) | O_NONBLOCK);
    fcntl(signal_pipe[i], F_SETFD, FD_CLOEXEC);
  }
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_handler = on_signal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGWINCH, &action, NULL);
  sigaction(SIGINT, &action, NULL);

  terminal_enter();
  editor_set_output(editor, &output);
  editor_probe_shared_register(editor);
  watch_register();
  draw();
  flush();

  KeyParser parser = {{0}, {0}};
  bool esc_timer_active = false;
  long long esc_deadline = 0;
  static char buffer[65536];
  for (;;) {
    struct pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0},
                            {signal_pipe[0], POLLIN, 0}};
    int timeout = -1;
    long long now = now_ms();
    if (timer_active) {
      long long left = timer_deadline - now;
      timeout = left < 0 ? 0 : (int)left;
    }
    if (esc_timer_active) {
      long long left = esc_deadline - now;
      int esc_timeout = left < 0 ? 0 : (int)left;
      if (timeout < 0 || esc_timeout < timeout) timeout = esc_timeout;
    }
    int ready = poll(fds, 2, timeout);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if (fds[1].revents & POLLIN) {
      char signals[64];
      ssize_t n = read(signal_pipe[0], signals, sizeof signals);
      bool interrupted = false, resized = false;
      for (ssize_t i = 0; i < n; i++) {
        if (signals[i] == 'i') interrupted = true;
        else resized = true;
      }
      if (interrupted) editor_interrupt(editor);
      if (resized) editor_redraw(editor);
      if (n > 0) draw();
    }

    if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      ssize_t n = read(STDIN_FILENO, buffer, sizeof buffer);
      if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
      // The terminal is gone.
      if (n <= 0) break;
      Keys keys = {0};
      bool decoded = key_parser_feed(&parser, buffer, (size_t)n, &keys);
      for (size_t i = 0; i < keys.len; i++) {
        editor_handle_key(editor, &keys.data[i]);
        if (editor_quit(editor)) finish();
      }
      keys_free(&keys);
      if (key_parser_pending_esc(&parser)) {
        esc_timer_active = true;
        esc_deadline = now_ms() + ESC_TIMEOUT_MS;
      } else {
        esc_timer_active = false;
      }
      if (decoded) {
        watch_register();
        draw();
      }
    }

    if (esc_timer_active && now_ms() >= esc_deadline) {
      Keys keys = {0};
      key_parser_flush_esc(&parser, &keys);
      for (size_t i = 0; i < keys.len; i++) {
        editor_handle_key(editor, &keys.data[i]);
        if (editor_quit(editor)) finish();
      }
      keys_free(&keys);
      if (key_parser_pending_esc(&parser)) {
        esc_deadline = now_ms() + ESC_TIMEOUT_MS;
      } else {
        esc_timer_active = false;
      }
      watch_register();
      draw();
    }

    if (timer_active && now_ms() >= timer_deadline) {
      timer_active = false;
      editor_register_timed_out(editor, timer_request);
      if (editor_quit(editor)) finish();
      watch_register();
      draw();
    }
    flush();
  }
  finish();
}
