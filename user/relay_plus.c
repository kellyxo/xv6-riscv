// relay_plus.c


#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

#define MAXLINE 128
#define MAXWORKERS 8

void
strip_newline(char *s)
{
  int i = 0;
  while (s[i]) {
    if (s[i] == '\n') {
      s[i] = '\0';
      return;
    }
    i++;
  }
}

// Compare first n characters of two strings.
// Returns 0 if equal.
int
strncmp_local(const char *a, const char *b, int n)
{
  int i;
  for (i = 0; i < n; i++) {
    if (a[i] != b[i])
      return a[i] - b[i];
    if (a[i] == '\0')
      return 0;
  }
  return 0;
}

// Simple atoi: convert string to integer. Returns -1 on invalid input.
int
parse_int(const char *s)
{
  int val = 0;
  if (*s == '\0')
    return -1;
  while (*s) {
    if (*s < '0' || *s > '9')
      return -1;
    val = val * 10 + (*s - '0');
    s++;
  }
  return val;
}

// Write exactly MAXLINE bytes to a pipe (fixed-size message protocol).
// This ensures reads and writes are aligned and avoids framing issues
// with xv6's byte-stream pipes.
void
write_msg(int fd, const char *msg)
{
  char buf[MAXLINE];
  memset(buf, 0, sizeof(buf));
  strcpy(buf, msg);
  write(fd, buf, MAXLINE);
}

// Read exactly MAXLINE bytes from a pipe (fixed-size message protocol).
// Returns number of bytes read, or <= 0 on error/EOF.
int
read_msg(int fd, char *buf)
{
  memset(buf, 0, MAXLINE);
  int total = 0;
  // Keep reading until we have MAXLINE bytes or pipe closes.
  while (total < MAXLINE) {
    int n = read(fd, buf + total, MAXLINE - total);
    if (n <= 0)
      return n;
    total += n;
  }
  return total;
}

// Worker process: reads a command from parent, appends its ID tag, writes back.
// Loops until it receives ":quit" (the termination signal from parent).
void
worker(int id, int read_fd, int write_fd)
{
  char buf[MAXLINE];

  while (1) {
    // Block until parent sends a fixed-size message.
    if (read_msg(read_fd, buf) <= 0) {
      break;  // pipe closed
    }

    // Check for termination signal.
    if (strcmp(buf, ":quit") == 0) {
      break;
    }

    // Append worker ID tag, e.g., " [W1]"
    char out[MAXLINE];
    memset(out, 0, sizeof(out));
    strcpy(out, buf);

    char suffix[8];
    memset(suffix, 0, sizeof(suffix));
    suffix[0] = ' ';
    suffix[1] = '[';
    suffix[2] = 'W';
    suffix[3] = '0' + id;  // assumes id < 10
    suffix[4] = ']';
    suffix[5] = '\0';

    int len = strlen(out);
    strcpy(out + len, suffix);

    // Send modified message back to parent using fixed-size protocol.
    write_msg(write_fd, out);
  }

  close(read_fd);
  close(write_fd);
  exit(0);
}

int
main(int argc, char *argv[])
{
  if (argc != 2) {
    fprintf(2, "Usage: relay_plus <num_workers>\n");
    exit(1);
  }

  int n = atoi(argv[1]);
  if (n <= 0 || n > MAXWORKERS) {
    fprintf(2, "Number of workers must be between 1 and %d\n", MAXWORKERS);
    exit(1);
  }

  // Star topology: each worker i (1..n) has two pipes:
  //   parent_to_worker[i]: parent writes, worker reads
  //   worker_to_parent[i]: worker writes, parent reads
  int parent_to_worker[MAXWORKERS + 1][2];  // [i][0]=read, [i][1]=write
  int worker_to_parent[MAXWORKERS + 1][2];  // [i][0]=read, [i][1]=write

  // Create pipes for each worker.
  for (int i = 1; i <= n; i++) {
    pipe(parent_to_worker[i]);
    pipe(worker_to_parent[i]);
  }

  // Fork worker processes.
  for (int i = 1; i <= n; i++) {
    int pid = fork();
    if (pid < 0) {
      fprintf(2, "fork failed\n");
      exit(1);
    }
    if (pid == 0) {
      // Child: close all pipe ends except its own read and write.
      for (int j = 1; j <= n; j++) {
        if (j == i) {
          // Keep read end of parent_to_worker and write end of worker_to_parent.
          close(parent_to_worker[j][1]);  // close parent's write end
          close(worker_to_parent[j][0]);  // close parent's read end
        } else {
          // Close all pipe ends for other workers.
          close(parent_to_worker[j][0]);
          close(parent_to_worker[j][1]);
          close(worker_to_parent[j][0]);
          close(worker_to_parent[j][1]);
        }
      }
      worker(i, parent_to_worker[i][0], worker_to_parent[i][1]);
      // worker() calls exit(0), should not reach here.
    }
  }

  // Parent: close the pipe ends used by workers.
  for (int i = 1; i <= n; i++) {
    close(parent_to_worker[i][0]);  // parent doesn't read from parent_to_worker
    close(worker_to_parent[i][1]);  // parent doesn't write to worker_to_parent
  }

  char cmd_buf[MAXLINE];
  char mode_buf[MAXLINE];

  // Main interaction loop.
  while (1) {
    // Prompt for command.
    printf("Enter command: ");
    memset(cmd_buf, 0, sizeof(cmd_buf));
    gets(cmd_buf, sizeof(cmd_buf));
    strip_newline(cmd_buf);

    // Check for exit command.
    if (strcmp(cmd_buf, ":exit") == 0 || strcmp(cmd_buf, ":EXIT") == 0) {
      // Send termination signal to all workers.
      for (int i = 1; i <= n; i++) {
        write_msg(parent_to_worker[i][1], ":quit");
      }
      // Wait for all workers to exit.
      for (int i = 0; i < n; i++) {
        wait(0);
      }
      // Close remaining pipe ends.
      for (int i = 1; i <= n; i++) {
        close(parent_to_worker[i][1]);
        close(worker_to_parent[i][0]);
      }
      exit(0);
    }

    // Prompt for mode.
    printf("Mode (:all | :first k | :skip k): ");
    memset(mode_buf, 0, sizeof(mode_buf));
    gets(mode_buf, sizeof(mode_buf));
    strip_newline(mode_buf);

    // Determine which workers to use.
    // selected[i] == 1 means worker i participates.
    int selected[MAXWORKERS + 1];
    memset(selected, 0, sizeof(selected));
    int valid = 1;

    if (strcmp(mode_buf, ":all") == 0) {
      // All workers participate.
      for (int i = 1; i <= n; i++)
        selected[i] = 1;

    } else if (strncmp_local(mode_buf, ":first ", 7) == 0) {
      // Parse k from ":first k"
      int k = parse_int(mode_buf + 7);
      if (k <= 0 || k > n) {
        printf("Error: invalid value for :first (must be between 1 and %d)\n", n);
        valid = 0;
      } else {
        for (int i = 1; i <= k; i++)
          selected[i] = 1;
      }

    } else if (strncmp_local(mode_buf, ":skip ", 6) == 0) {
      // Parse k from ":skip k"
      int k = parse_int(mode_buf + 6);
      if (k <= 0 || k > n) {
        printf("Error: worker %d does not exist\n", k);
        valid = 0;
      } else {
        for (int i = 1; i <= n; i++)
          selected[i] = 1;
        selected[k] = 0;
      }

    } else {
      printf("Error: invalid mode\n");
      valid = 0;
    }

    if (!valid)
      continue;

    // Send command to selected workers and collect results.
    // The parent sends the accumulated result to each selected worker
    // in order. Each worker appends its tag and sends it back.
    // This preserves the ordering: [W1] [W2] [W3].
    char result[MAXLINE];
    memset(result, 0, sizeof(result));
    strcpy(result, cmd_buf);  // start with original command

    for (int i = 1; i <= n; i++) {
      if (!selected[i])
        continue;

      // Send current accumulated result to worker i.
      write_msg(parent_to_worker[i][1], result);

      // Read back modified result from worker i.
      read_msg(worker_to_parent[i][0], result);
    }

    printf("Result: %s\n", result);
  }

  exit(0);
}