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
/*
 * Alonzo S-expression Lisp Listener command parser (pure C11, no alloc).
 */
#include "listener.h"

#define ALONZO_TOK_MAX 32u

typedef struct
{
  const uint8_t *buf;
  size_t len;
  size_t pos;
} scan_t;

typedef struct
{
  uint8_t data[ALONZO_TOK_MAX + 1u];
  uint8_t len;
  bool quoted;
} tok_t;

static bool is_ws (uint8_t c)
{
  return c == (uint8_t)' ' || c == (uint8_t)'\t' || c == (uint8_t)'\r'
         || c == (uint8_t)'\n';
}

static bool is_delim (uint8_t c)
{
  return is_ws (c) || c == (uint8_t)'(' || c == (uint8_t)')'
         || c == (uint8_t)';' || c == (uint8_t)'"';
}

static void skip_ws (scan_t *s)
{
  while (s->pos < s->len && is_ws (s->buf[s->pos]))
    s->pos++;
}

static void skip_comment (scan_t *s)
{
  if (s->pos < s->len && s->buf[s->pos] == (uint8_t)';')
    s->pos = s->len;
}

static bool read_token (scan_t *s, tok_t *tok)
{
  uint8_t n = 0u;

  *tok = (tok_t){0};
  skip_ws (s);
  if (s->pos >= s->len)
    return false;

  if (s->buf[s->pos] == (uint8_t)'"')
  {
    tok->quoted = true;
    s->pos++;
    while (s->pos < s->len && s->buf[s->pos] != (uint8_t)'"')
    {
      if (n >= ALONZO_TOK_MAX)
        return false;
      tok->data[n] = s->buf[s->pos];
      n = (uint8_t)(n + 1u);
      s->pos++;
    }
    if (s->pos >= s->len || s->buf[s->pos] != (uint8_t)'"')
      return false;
    s->pos++;
    tok->data[n] = 0u;
    tok->len = n;
    return true;
  }

  tok->quoted = false;
  if (is_delim (s->buf[s->pos]))
    return false;

  while (s->pos < s->len && !is_delim (s->buf[s->pos]))
  {
    if (n >= ALONZO_TOK_MAX)
      return false;
    tok->data[n] = s->buf[s->pos];
    n = (uint8_t)(n + 1u);
    s->pos++;
  }
  tok->data[n] = 0u;
  tok->len = n;
  return n > 0u;
}

static bool tok_eq (const tok_t *tok, const char *lit, uint8_t lit_len)
{
  uint8_t i;

  if (tok->len != lit_len)
    return false;
  for (i = 0u; i < lit_len; i++)
  {
    if (tok->data[i] != (uint8_t)lit[i])
      return false;
  }
  return true;
}

static void copy_arg (alonzo_cmd *out, const tok_t *tok)
{
  uint8_t i;
  uint8_t n = tok->len;

  if (n > ALONZO_XFER_NAME_MAX)
    n = ALONZO_XFER_NAME_MAX;
  for (i = 0u; i < n; i++)
    out->arg[i] = tok->data[i];
  out->arg[n] = 0u;
  out->arg_len = n;
}

static bool parse_led_color (const tok_t *tok, alonzo_led_color *color_out)
{
  tok_t stripped = {0};
  const tok_t *t = tok;
  uint8_t i;

  if (tok->quoted)
    return false;

  if (tok->len > 1u && tok->data[0] == (uint8_t)'\'')
  {
    stripped.quoted = false;
    stripped.len = (uint8_t)(tok->len - 1u);
    for (i = 0u; i < stripped.len; i++)
      stripped.data[i] = tok->data[i + 1u];
    stripped.data[stripped.len] = 0u;
    t = &stripped;
  }

  if (tok_eq (t, "red", 3u))
  {
    *color_out = ALONZO_LED_RED;
    return true;
  }
  if (tok_eq (t, "green", 5u))
  {
    *color_out = ALONZO_LED_GREEN;
    return true;
  }
  if (tok_eq (t, "blue", 4u))
  {
    *color_out = ALONZO_LED_BLUE;
    return true;
  }
  if (tok_eq (t, "white", 5u))
  {
    *color_out = ALONZO_LED_WHITE;
    return true;
  }
  return false;
}

static bool parse_bool (const tok_t *tok, bool *val_out)
{
  if (tok->quoted)
    return false;
  if (tok_eq (tok, "#t", 2u))
  {
    *val_out = true;
    return true;
  }
  if (tok_eq (tok, "#f", 2u))
  {
    *val_out = false;
    return true;
  }
  return false;
}

static bool finish_form (scan_t *s, bool is_sexp)
{
  skip_ws (s);
  if (is_sexp)
  {
    if (s->pos >= s->len || s->buf[s->pos] != (uint8_t)')')
      return false;
    s->pos++;
    skip_ws (s);
  }
  skip_comment (s);
  return s->pos == s->len;
}

static void reset_cmd (alonzo_cmd *out)
{
  uint8_t i;

  out->kind = ALONZO_CMD_ERROR;
  out->run_builtin = false;
  out->led_color = ALONZO_LED_RED;
  out->led_on = false;
  out->usb_disk_on = false;
  out->arg_len = 0u;
  for (i = 0u; i <= ALONZO_XFER_NAME_MAX; i++)
    out->arg[i] = 0u;
}

bool alonzo_listener_parse (const uint8_t *line, size_t len, alonzo_cmd *out)
{
  scan_t s;
  tok_t cmd = {0};
  tok_t arg1 = {0};
  tok_t arg2 = {0};
  bool is_sexp;

  if (out == NULL)
    return false;
  reset_cmd (out);

  if (line == NULL || len > ALONZO_LISTENER_LINE_MAX)
    return false;
  if (len == 0u)
  {
    out->kind = ALONZO_CMD_EMPTY;
    return true;
  }

  s.buf = line;
  s.len = len;
  s.pos = 0u;

  skip_ws (&s);
  skip_comment (&s);
  if (s.pos >= s.len)
  {
    out->kind = ALONZO_CMD_EMPTY;
    return true;
  }

  if (s.buf[s.pos] == (uint8_t)'(')
  {
    is_sexp = true;
    s.pos++;
  }
  else if (s.buf[s.pos] == (uint8_t)',')
  {
    is_sexp = false;
    s.pos++;
  }
  else
  {
    return false;
  }

  if (!read_token (&s, &cmd) || cmd.quoted)
    return false;

  if (tok_eq (&cmd, "help", 4u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_HELP;
    return true;
  }
  if (tok_eq (&cmd, "ls", 2u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_LS;
    return true;
  }
  if (tok_eq (&cmd, "info", 4u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_INFO;
    return true;
  }
  if (tok_eq (&cmd, "gc", 2u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_GC;
    return true;
  }
  if (tok_eq (&cmd, "gc-stats", 8u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_GC_STATS;
    return true;
  }
  if (tok_eq (&cmd, "gc-bench", 8u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_GC_BENCH;
    return true;
  }
  if (tok_eq (&cmd, "gc-step-bench", 13u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_GC_STEP_BENCH;
    return true;
  }
  if (tok_eq (&cmd, "reset", 5u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_RESET;
    return true;
  }
  if (tok_eq (&cmd, "sd-diag", 7u))
  {
    if (!finish_form (&s, is_sexp))
      return false;
    out->kind = ALONZO_CMD_SD_DIAG;
    return true;
  }

  if (tok_eq (&cmd, "run", 3u))
  {
    if (!read_token (&s, &arg1))
      return false;
    if (!finish_form (&s, is_sexp))
      return false;
    if (!arg1.quoted && tok_eq (&arg1, "builtin", 7u))
    {
      out->kind = ALONZO_CMD_RUN;
      out->run_builtin = true;
      return true;
    }
    if (!alonzo_valid_filename (arg1.data, arg1.len))
      return false;
    out->kind = ALONZO_CMD_RUN;
    copy_arg (out, &arg1);
    return true;
  }

  if (tok_eq (&cmd, "boot", 4u) || tok_eq (&cmd, "rm", 2u)
      || tok_eq (&cmd, "cat", 3u))
  {
    if (!read_token (&s, &arg1))
      return false;
    if (!finish_form (&s, is_sexp))
      return false;
    if (!alonzo_valid_filename (arg1.data, arg1.len))
      return false;
    if (tok_eq (&cmd, "boot", 4u))
      out->kind = ALONZO_CMD_BOOT;
    else if (tok_eq (&cmd, "rm", 2u))
      out->kind = ALONZO_CMD_RM;
    else
      out->kind = ALONZO_CMD_CAT;
    copy_arg (out, &arg1);
    return true;
  }

  if (tok_eq (&cmd, "led", 3u))
  {
    alonzo_led_color color = ALONZO_LED_RED;
    bool on = false;

    if (!read_token (&s, &arg1) || !read_token (&s, &arg2))
      return false;
    if (!finish_form (&s, is_sexp))
      return false;
    if (!parse_led_color (&arg1, &color) || !parse_bool (&arg2, &on))
      return false;
    out->kind = ALONZO_CMD_LED;
    out->led_color = color;
    out->led_on = on;
    return true;
  }

  if (tok_eq (&cmd, "usb-disk", 8u))
  {
    bool on = false;

    if (!read_token (&s, &arg1))
      return false;
    if (!finish_form (&s, is_sexp))
      return false;
    if (!parse_bool (&arg1, &on))
      return false;
    out->kind = ALONZO_CMD_USB_DISK;
    out->usb_disk_on = on;
    return true;
  }

  return false;
}
