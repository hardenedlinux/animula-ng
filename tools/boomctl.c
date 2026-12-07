// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * boomctl: zero-dependency CLI for loading models and policies into the
 * animula-boom kernel module and querying /dev/animula-boom.
 *
 * Uses plain open/read/write/close only (no ioctl):
 *   - /dev/animula-boom-ctl   one write() = one complete .lef program
 *   - /dev/animula-boom-model streaming write() chunks; close() triggers
 *                             kernel flush(), verification, and RCU swap
 *   - /dev/animula-boom       write one S-Expr query, read one S-Expr answer
 *   - /sys/kernel/animula-boom/{version,status,last_error}
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEFAULT_CTL_DEV "/dev/animula-boom-ctl"
#define DEFAULT_MODEL_DEV "/dev/animula-boom-model"
#define DEFAULT_QUERY_DEV "/dev/animula-boom"
#define DEFAULT_SYSFS_DIR "/sys/kernel/animula-boom"

#define MAX_LEF_BYTES (256u * 1024u)
#define STREAM_CHUNK (64u * 1024u)
#define QUERY_MAX 512u
#define ANSWER_MAX 1024u

static void usage (FILE *out)
{
  fprintf (out, "Usage:\n"
                "  boomctl load-policy <file.lef> [ctl-dev]\n"
                "  boomctl load-model  <file.sbl> [model-dev]\n"
                "  boomctl query       <sexp>     [query-dev]\n"
                "  boomctl status      [sysfs-dir]\n");
}

static void print_last_error (const char *sysfs_dir)
{
  char path[256];
  char buf[256];
  int fd;
  ssize_t n;

  if (snprintf (path, sizeof (path), "%s/last_error", sysfs_dir)
      >= (int)sizeof (path))
    return;
  fd = open (path, O_RDONLY);
  if (fd < 0)
    return;
  n = read (fd, buf, sizeof (buf) - 1u);
  close (fd);
  if (n > 0)
  {
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
      buf[--n] = '\0';
    if (n > 0)
      fprintf (stderr, "boomctl: kernel last_error: %s\n", buf);
  }
}

static int read_all_file (const char *path, uint8_t **out_buf, size_t *out_len,
                          size_t max_bytes)
{
  int fd;
  struct stat st;
  uint8_t *buf;
  size_t total = 0u;
  size_t cap;

  fd = open (path, O_RDONLY);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", path, strerror (errno));
    return -1;
  }
  if (fstat (fd, &st) != 0)
  {
    fprintf (stderr, "boomctl: fstat '%s': %s\n", path, strerror (errno));
    close (fd);
    return -1;
  }
  if (!S_ISREG (st.st_mode))
  {
    fprintf (stderr, "boomctl: '%s' is not a regular file\n", path);
    close (fd);
    return -1;
  }
  if (st.st_size <= 0 || (uint64_t)st.st_size > (uint64_t)max_bytes)
  {
    fprintf (stderr, "boomctl: '%s' size %lld out of range (1..%zu bytes)\n",
             path, (long long)st.st_size, max_bytes);
    close (fd);
    return -1;
  }
  cap = (size_t)st.st_size;
  buf = malloc (cap);
  if (!buf)
  {
    fprintf (stderr, "boomctl: out of memory (%zu bytes)\n", cap);
    close (fd);
    return -1;
  }
  while (total < cap)
  {
    ssize_t r = read (fd, buf + total, cap - total);
    if (r < 0)
    {
      if (errno == EINTR)
        continue;
      fprintf (stderr, "boomctl: read '%s': %s\n", path, strerror (errno));
      free (buf);
      close (fd);
      return -1;
    }
    if (r == 0)
      break;
    total += (size_t)r;
  }
  close (fd);
  if (total == 0u)
  {
    fprintf (stderr, "boomctl: '%s' is empty\n", path);
    free (buf);
    return -1;
  }
  *out_buf = buf;
  *out_len = total;
  return 0;
}

static int cmd_load_policy (const char *path, const char *dev)
{
  uint8_t *buf = NULL;
  size_t len = 0u;
  int fd;
  ssize_t w;

  if (read_all_file (path, &buf, &len, MAX_LEF_BYTES) != 0)
    return 1;

  fd = open (dev, O_WRONLY);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", dev, strerror (errno));
    free (buf);
    return 1;
  }

  /* /dev/animula-boom-ctl expects one complete .lef per write(). */
  do
  {
    w = write (fd, buf, len);
  } while (w < 0 && errno == EINTR);

  if (w < 0 || (size_t)w != len)
  {
    int saved = errno;
    if (w < 0)
      fprintf (stderr, "boomctl: write '%s': %s\n", dev, strerror (saved));
    else
      fprintf (stderr, "boomctl: short write to '%s' (%zd of %zu bytes)\n", dev,
               w, len);
    close (fd);
    free (buf);
    print_last_error (DEFAULT_SYSFS_DIR);
    return 1;
  }

  if (close (fd) != 0)
  {
    fprintf (stderr, "boomctl: close '%s': %s\n", dev, strerror (errno));
    free (buf);
    print_last_error (DEFAULT_SYSFS_DIR);
    return 1;
  }

  free (buf);
  return 0;
}

static int write_all (int fd, const uint8_t *buf, size_t len)
{
  size_t off = 0u;

  while (off < len)
  {
    ssize_t w = write (fd, buf + off, len - off);
    if (w < 0)
    {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (w == 0)
    {
      errno = EIO;
      return -1;
    }
    off += (size_t)w;
  }
  return 0;
}

static int cmd_load_model (const char *path, const char *dev)
{
  int in_fd = -1;
  int out_fd = -1;
  uint8_t *buf = NULL;
  struct stat st;
  int rc = 1;

  in_fd = open (path, O_RDONLY);
  if (in_fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", path, strerror (errno));
    return 1;
  }
  if (fstat (in_fd, &st) != 0 || !S_ISREG (st.st_mode) || st.st_size <= 0)
  {
    fprintf (stderr, "boomctl: '%s' must be a non-empty regular file\n", path);
    goto out;
  }

  buf = malloc (STREAM_CHUNK);
  if (!buf)
  {
    fprintf (stderr, "boomctl: out of memory\n");
    goto out;
  }

  out_fd = open (dev, O_WRONLY);
  if (out_fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", dev, strerror (errno));
    goto out;
  }

  for (;;)
  {
    ssize_t r = read (in_fd, buf, STREAM_CHUNK);
    if (r < 0)
    {
      if (errno == EINTR)
        continue;
      fprintf (stderr, "boomctl: read '%s': %s\n", path, strerror (errno));
      goto out;
    }
    if (r == 0)
      break;
    if (write_all (out_fd, buf, (size_t)r) != 0)
    {
      fprintf (stderr, "boomctl: write '%s': %s\n", dev, strerror (errno));
      print_last_error (DEFAULT_SYSFS_DIR);
      goto out;
    }
  }

  /* close() invokes f_op->flush() in the kernel, which verifies and
   * RCU-swaps the staged model package and returns errno on failure. */
  if (close (out_fd) != 0)
  {
    out_fd = -1;
    fprintf (stderr, "boomctl: commit '%s': %s\n", dev, strerror (errno));
    print_last_error (DEFAULT_SYSFS_DIR);
    goto out;
  }
  out_fd = -1;
  rc = 0;

out:
  if (out_fd >= 0)
    close (out_fd);
  if (in_fd >= 0)
    close (in_fd);
  free (buf);
  return rc;
}

static int cmd_query (const char *sexp, const char *dev)
{
  size_t qlen = strlen (sexp);
  char ans[ANSWER_MAX + 1u];
  int fd;
  ssize_t w;
  ssize_t r;

  if (qlen == 0u || qlen > QUERY_MAX)
  {
    fprintf (stderr, "boomctl: query length %zu out of range (1..%u)\n", qlen,
             QUERY_MAX);
    return 1;
  }

  fd = open (dev, O_RDWR);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", dev, strerror (errno));
    return 1;
  }

  do
  {
    w = write (fd, sexp, qlen);
  } while (w < 0 && errno == EINTR);

  if (w < 0 || (size_t)w != qlen)
  {
    fprintf (stderr, "boomctl: write '%s': %s\n", dev,
             w < 0 ? strerror (errno) : "short write");
    close (fd);
    return 1;
  }

  do
  {
    r = read (fd, ans, ANSWER_MAX);
  } while (r < 0 && errno == EINTR);

  close (fd);
  if (r < 0)
  {
    fprintf (stderr, "boomctl: read '%s': %s\n", dev, strerror (errno));
    return 1;
  }
  if (r > 0)
  {
    if (fwrite (ans, 1u, (size_t)r, stdout) != (size_t)r)
      return 1;
    if (ans[r - 1] != '\n')
      fputc ('\n', stdout);
  }
  return 0;
}

static int print_sysfs_attr (const char *dir, const char *name)
{
  char path[256];
  char buf[1024];
  int fd;
  ssize_t n;

  if (snprintf (path, sizeof (path), "%s/%s", dir, name) >= (int)sizeof (path))
    return -1;
  fd = open (path, O_RDONLY);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", path, strerror (errno));
    return -1;
  }
  n = read (fd, buf, sizeof (buf) - 1u);
  close (fd);
  if (n < 0)
  {
    fprintf (stderr, "boomctl: read '%s': %s\n", path, strerror (errno));
    return -1;
  }
  buf[n] = '\0';
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
    buf[--n] = '\0';
  printf ("%s: %s\n", name, buf);
  return 0;
}

static int cmd_status (const char *sysfs_dir)
{
  int rc = 0;

  if (print_sysfs_attr (sysfs_dir, "version") != 0)
    rc = 1;
  if (print_sysfs_attr (sysfs_dir, "status") != 0)
    rc = 1;
  if (print_sysfs_attr (sysfs_dir, "last_error") != 0)
    rc = 1;
  return rc;
}

int main (int argc, char **argv)
{
  if (argc < 2 || strcmp (argv[1], "-h") == 0
      || strcmp (argv[1], "--help") == 0)
  {
    usage (argc < 2 ? stderr : stdout);
    return argc < 2 ? 2 : 0;
  }

  if (strcmp (argv[1], "load-policy") == 0)
  {
    if (argc < 3 || argc > 4)
    {
      usage (stderr);
      return 2;
    }
    return cmd_load_policy (argv[2], argc == 4 ? argv[3] : DEFAULT_CTL_DEV);
  }
  if (strcmp (argv[1], "load-model") == 0)
  {
    if (argc < 3 || argc > 4)
    {
      usage (stderr);
      return 2;
    }
    return cmd_load_model (argv[2], argc == 4 ? argv[3] : DEFAULT_MODEL_DEV);
  }
  if (strcmp (argv[1], "query") == 0)
  {
    if (argc < 3 || argc > 4)
    {
      usage (stderr);
      return 2;
    }
    return cmd_query (argv[2], argc == 4 ? argv[3] : DEFAULT_QUERY_DEV);
  }
  if (strcmp (argv[1], "status") == 0)
  {
    if (argc > 3)
    {
      usage (stderr);
      return 2;
    }
    return cmd_status (argc == 3 ? argv[2] : DEFAULT_SYSFS_DIR);
  }

  fprintf (stderr, "boomctl: unknown command '%s'\n", argv[1]);
  usage (stderr);
  return 2;
}
