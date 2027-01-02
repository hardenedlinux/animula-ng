/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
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
 *
 * The kernel interfaces keep their S-expression form; only `status` parses
 * the sysfs answer for display and prints it as a YAML-like block.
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

#define MAX_LEF_BYTES (512u * 1024u)
#define STREAM_CHUNK (64u * 1024u)
#define QUERY_MAX 65536u
#define ANSWER_MAX 8192u

static void usage (FILE *out)
{
  fprintf (out, "Usage:\n"
                "  boomctl load-policy <file.lef> [ctl-dev]\n"
                "  boomctl load-model  <file.sbm> [model-dev]\n"
                "  boomctl query       <sexp|->   [query-dev]\n"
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

static int read_stdin_query (char **out_buf, size_t *out_len)
{
  char *buf = malloc (QUERY_MAX + 1u);
  size_t total = 0u;

  if (!buf)
  {
    fprintf (stderr, "boomctl: out of memory\n");
    return -1;
  }
  while (total <= QUERY_MAX)
  {
    ssize_t r = read (STDIN_FILENO, buf + total, (QUERY_MAX + 1u) - total);
    if (r < 0)
    {
      if (errno == EINTR)
        continue;
      fprintf (stderr, "boomctl: read stdin: %s\n", strerror (errno));
      free (buf);
      return -1;
    }
    if (r == 0)
      break;
    total += (size_t)r;
  }
  if (total == 0u || total > QUERY_MAX)
  {
    fprintf (stderr, "boomctl: stdin query length %zu out of range (1..%u)\n",
             total, QUERY_MAX);
    free (buf);
    return -1;
  }
  buf[total] = '\0';
  *out_buf = buf;
  *out_len = total;
  return 0;
}

static int cmd_query (const char *sexp, const char *dev)
{
  char *owned_req = NULL;
  const char *req = sexp;
  size_t qlen = 0u;
  char *ans;
  int fd;
  ssize_t w;
  ssize_t r;

  if (strcmp (sexp, "-") == 0)
  {
    if (read_stdin_query (&owned_req, &qlen) != 0)
      return 1;
    req = owned_req;
  }
  else
  {
    qlen = strlen (sexp);
    if (qlen == 0u || qlen > QUERY_MAX)
    {
      fprintf (stderr, "boomctl: query length %zu out of range (1..%u)\n", qlen,
               QUERY_MAX);
      return 1;
    }
  }

  ans = malloc (ANSWER_MAX + 1u);
  if (!ans)
  {
    fprintf (stderr, "boomctl: out of memory\n");
    free (owned_req);
    return 1;
  }

  fd = open (dev, O_RDWR);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", dev, strerror (errno));
    free (ans);
    free (owned_req);
    return 1;
  }

  do
  {
    w = write (fd, req, qlen);
  } while (w < 0 && errno == EINTR);

  if (w < 0 || (size_t)w != qlen)
  {
    fprintf (stderr, "boomctl: write '%s': %s\n", dev,
             w < 0 ? strerror (errno) : "short write");
    close (fd);
    free (ans);
    free (owned_req);
    return 1;
  }

  do
  {
    r = read (fd, ans, ANSWER_MAX);
  } while (r < 0 && errno == EINTR);

  close (fd);
  free (owned_req);
  if (r < 0)
  {
    fprintf (stderr, "boomctl: read '%s': %s\n", dev, strerror (errno));
    free (ans);
    return 1;
  }
  if (r > 0)
  {
    int rc = 0;
    if (fwrite (ans, 1u, (size_t)r, stdout) != (size_t)r)
      rc = 1;
    else if (ans[r - 1] != '\n')
      fputc ('\n', stdout);
    free (ans);
    return rc;
  }
  free (ans);
  return 0;
}

static char *read_sysfs_attr (const char *dir, const char *name)
{
  char path[256];
  char buf[4096];
  int fd;
  ssize_t n;
  char *out;

  if (snprintf (path, sizeof (path), "%s/%s", dir, name) >= (int)sizeof (path))
    return NULL;
  fd = open (path, O_RDONLY);
  if (fd < 0)
  {
    fprintf (stderr, "boomctl: open '%s': %s\n", path, strerror (errno));
    return NULL;
  }
  n = read (fd, buf, sizeof (buf) - 1u);
  close (fd);
  if (n < 0)
  {
    fprintf (stderr, "boomctl: read '%s': %s\n", path, strerror (errno));
    return NULL;
  }
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
    n--;
  buf[n] = '\0';
  out = malloc ((size_t)n + 1u);
  if (out == NULL)
  {
    fprintf (stderr, "boomctl: out of memory\n");
    return NULL;
  }
  memcpy (out, buf, (size_t)n + 1u);
  return out;
}

/* ---- status S-expression -> YAML-like rendering ---------------------- */

#define YAML_MAX_NODES 512u
#define YAML_MAX_DEPTH 16u

enum y_kind
{
  Y_ATOM = 0,
  Y_STRING = 1,
  Y_LIST = 2
};

struct y_node
{
  enum y_kind kind;
  const char *text;
  size_t len;
  struct y_node *first;
  struct y_node *last;
  struct y_node *next;
};

struct y_parser
{
  const char *src;
  size_t len;
  size_t pos;
  size_t used;
  int failed;
  struct y_node nodes[YAML_MAX_NODES];
};

static void y_skip_ws (struct y_parser *y)
{
  while (y->pos < y->len)
  {
    char c = y->src[y->pos];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
      y->pos++;
    else
      break;
  }
}

static struct y_node *y_parse (struct y_parser *y, unsigned depth)
{
  struct y_node *node;
  size_t start;
  char c;

  if (depth > YAML_MAX_DEPTH)
  {
    y->failed = 1;
    return NULL;
  }
  y_skip_ws (y);
  if (y->pos >= y->len)
  {
    y->failed = 1;
    return NULL;
  }
  start = y->pos;
  c = y->src[y->pos];

  if (c == '(')
  {
    y->pos++;
    if (y->used >= YAML_MAX_NODES)
    {
      y->failed = 1;
      return NULL;
    }
    node = &y->nodes[y->used++];
    memset (node, 0, sizeof (*node));
    node->kind = Y_LIST;
    for (;;)
    {
      struct y_node *child;

      y_skip_ws (y);
      if (y->pos >= y->len)
      {
        y->failed = 1;
        return NULL;
      }
      if (y->src[y->pos] == ')')
      {
        y->pos++;
        return node;
      }
      child = y_parse (y, depth + 1u);
      if (child == NULL)
        return NULL;
      if (node->first == NULL)
        node->first = child;
      else
        node->last->next = child;
      node->last = child;
    }
  }

  if (c == '"')
  {
    y->pos++;
    start = y->pos;
    while (y->pos < y->len)
    {
      if (y->src[y->pos] == '\\' && y->pos + 1u < y->len)
      {
        y->pos += 2u;
        continue;
      }
      if (y->src[y->pos] == '"')
        break;
      y->pos++;
    }
    if (y->pos >= y->len || y->used >= YAML_MAX_NODES)
    {
      y->failed = 1;
      return NULL;
    }
    node = &y->nodes[y->used++];
    memset (node, 0, sizeof (*node));
    node->kind = Y_STRING;
    node->text = y->src + start;
    node->len = y->pos - start;
    y->pos++;
    return node;
  }

  while (y->pos < y->len)
  {
    c = y->src[y->pos];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')'
        || c == '"')
      break;
    y->pos++;
  }
  if (y->pos == start || y->used >= YAML_MAX_NODES)
  {
    y->failed = 1;
    return NULL;
  }
  node = &y->nodes[y->used++];
  memset (node, 0, sizeof (*node));
  node->kind = Y_ATOM;
  node->text = y->src + start;
  node->len = y->pos - start;
  return node;
}

static int y_is_plain (const char *s, size_t n)
{
  size_t i;

  if (n == 0u)
    return 0;
  for (i = 0; i < n; i++)
  {
    char c = s[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
          || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'
          || c == '/'))
      return 0;
  }
  return 1;
}

static void y_print_quoted (const char *s, size_t n)
{
  size_t i;

  putchar ('\'');
  for (i = 0; i < n; i++)
  {
    if (s[i] == '\'')
      fputs ("''", stdout);
    else
      putchar ((unsigned char)s[i]);
  }
  putchar ('\'');
}

static void y_print_atom (const char *s, size_t n)
{
  if (n == 2u && s[0] == '#' && s[1] == 't')
  {
    fputs ("true", stdout);
    return;
  }
  if (n == 2u && s[0] == '#' && s[1] == 'f')
  {
    fputs ("false", stdout);
    return;
  }
  if (y_is_plain (s, n))
    fwrite (s, 1u, n, stdout);
  else
    y_print_quoted (s, n);
}

static void y_print_scalar (const struct y_node *node)
{
  if (node->kind == Y_ATOM)
    y_print_atom (node->text, node->len);
  else
  {
    putchar ('"');
    fwrite (node->text, 1u, node->len, stdout);
    putchar ('"');
  }
}

static int y_is_pair (const struct y_node *node)
{
  return node != NULL && node->kind == Y_LIST && node->first != NULL
         && node->first->next != NULL && node->first->next->next == NULL;
}

static int y_is_tagged_map (const struct y_node *node)
{
  const struct y_node *child;

  if (node == NULL || node->kind != Y_LIST || node->first == NULL
      || node->first->kind != Y_ATOM || node->first->next == NULL)
    return 0;
  for (child = node->first->next; child != NULL; child = child->next)
    if (!y_is_pair (child))
      return 0;
  return 1;
}

static int y_is_map (const struct y_node *node)
{
  const struct y_node *child;

  if (node == NULL || node->kind != Y_LIST || node->first == NULL)
    return 0;
  for (child = node->first; child != NULL; child = child->next)
    if (!y_is_pair (child))
      return 0;
  return 1;
}

/* Human-readable names and one-line explanations for the status keys the
 * kernel emits. Unknown keys are rendered unchanged. */
struct y_hint
{
  const char *key;
  const char *name;
  const char *comment;
};

static const struct y_hint y_status_hints[] = {
  {"loaded", "policy-loaded", "a policy is currently loaded"},
  {"signed", "signature-verified", "the loaded policy has a valid signature"},
  {"gen", "generation", "increments on every successful policy load"},
  {"loads", "successful-loads", NULL},
  {"swaps", "hot-swaps", "loads that replaced an already-loaded policy"},
  {"rejects", "rejected-loads", NULL},
  {"queries", "queries-served", NULL},
  {"events", "events-assessed", NULL},
  {"last", "last-init-status", "status of the most recent init run"},
  {"result", "init-result",
   "value returned by the policy program when it ran at load"},
  {"pool-used", "pool-used-bytes", NULL},
  {"pool-peak", "pool-peak-bytes", "high-water mark"},
  {"pool-size", "pool-size-bytes", "configured capacity"},
  {"gc", "gc-runs", NULL},
};

static const struct y_hint *y_find_hint (const struct y_node *key)
{
  size_t i;

  if (key->kind != Y_ATOM)
    return NULL;
  for (i = 0; i < sizeof (y_status_hints) / sizeof (y_status_hints[0]); i++)
  {
    const struct y_hint *hint = &y_status_hints[i];
    if (key->len == strlen (hint->key)
        && memcmp (key->text, hint->key, key->len) == 0)
      return hint;
  }
  return NULL;
}

static void y_print_key (const struct y_node *key)
{
  const struct y_hint *hint = y_find_hint (key);

  if (hint != NULL)
    fputs (hint->name, stdout);
  else
    y_print_scalar (key);
}

static int y_atom_is (const struct y_node *node, const char *s)
{
  return node->kind == Y_ATOM && node->len == strlen (s)
         && memcmp (node->text, s, node->len) == 0;
}

static void y_print_comment (const struct y_node *key, const struct y_node *val)
{
  const struct y_hint *hint = y_find_hint (key);

  if (hint == NULL)
    return;
  /* The demo policy runs its main at load and fails closed with -1 when
   * no verified model is loaded yet; call that out where it shows up. */
  if (strcmp (hint->key, "result") == 0 && y_atom_is (val, "-1"))
  {
    fputs ("  # value returned by the policy's load-time run; the bundled "
           "demo policy returns -1 there when no model is loaded yet",
           stdout);
    return;
  }
  if (hint->comment != NULL)
    printf ("  # %s", hint->comment);
}

static void y_render_block (const struct y_node *list, int indent);

static void y_render_pairs (const struct y_node *pair, int indent)
{
  for (; pair != NULL; pair = pair->next)
  {
    const struct y_node *key = pair->first;
    const struct y_node *val = key->next;

    printf ("%*s", indent, "");
    y_print_key (key);
    putchar (':');
    if (val->kind == Y_LIST)
    {
      y_print_comment (key, val);
      putchar ('\n');
      y_render_block (val, indent + 2);
    }
    else
    {
      putchar (' ');
      y_print_scalar (val);
      y_print_comment (key, val);
      putchar ('\n');
    }
  }
}

static void y_render_block (const struct y_node *list, int indent)
{
  const struct y_node *item;

  if (y_is_tagged_map (list))
  {
    printf ("%*s", indent, "");
    y_print_scalar (list->first);
    puts (":");
    y_render_pairs (list->first->next, indent + 2);
    return;
  }
  if (y_is_map (list))
  {
    y_render_pairs (list->first, indent);
    return;
  }
  for (item = list->first; item != NULL; item = item->next)
  {
    printf ("%*s- ", indent, "");
    if (item->kind == Y_LIST)
    {
      putchar ('\n');
      y_render_block (item, indent + 2);
    }
    else
    {
      y_print_scalar (item);
      putchar ('\n');
    }
  }
}

static void print_status_yaml (const char *sexp)
{
  struct y_parser *y = malloc (sizeof (*y));
  struct y_node *root;

  if (y == NULL)
  {
    printf ("status: %s\n", sexp);
    return;
  }
  memset (y, 0, sizeof (*y));
  y->src = sexp;
  y->len = strlen (sexp);
  root = y_parse (y, 0u);
  if (y->failed || !y_is_tagged_map (root))
    printf ("status: %s\n", sexp);
  else
    y_render_block (root, 0);
  free (y);
}

static int cmd_status (const char *sysfs_dir)
{
  char *version = read_sysfs_attr (sysfs_dir, "version");
  char *status = read_sysfs_attr (sysfs_dir, "status");
  char *last_error = read_sysfs_attr (sysfs_dir, "last_error");
  int rc = 0;

  if (version != NULL)
  {
    printf ("version: ");
    y_print_atom (version, strlen (version));
    putchar ('\n');
  }
  else
    rc = 1;

  if (status != NULL)
    print_status_yaml (status);
  else
    rc = 1;

  if (last_error != NULL)
  {
    printf ("last_error: ");
    if (last_error[0] == '\0')
      fputs ("none", stdout);
    else
      y_print_quoted (last_error, strlen (last_error));
    putchar ('\n');
  }
  else
    rc = 1;

  free (version);
  free (status);
  free (last_error);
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
