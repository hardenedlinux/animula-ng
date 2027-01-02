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
 * Rootless BlueZ (system D-Bus) BLE transport helper for animula-cli.
 *
 * Talks directly to org.bluez over a private libdbus-1 system connection.
 * Loaded lazily by GNU Guile via (system foreign) FFI.
 */
#define _POSIX_C_SOURCE 200809L

#include "animula_ble.h"

#include <ctype.h>
#include <dbus/dbus.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BLUEZ_BUS "org.bluez"
#define IFACE_OBJMGR "org.freedesktop.DBus.ObjectManager"
#define IFACE_PROPS "org.freedesktop.DBus.Properties"
#define IFACE_ADAPTER "org.bluez.Adapter1"
#define IFACE_DEVICE "org.bluez.Device1"
#define IFACE_GATT_CHAR "org.bluez.GattCharacteristic1"

#define UUID_SVC "a1000001-414e-494d-554c-410000000001"
#define UUID_TX "a1000002-414e-494d-554c-410000000001"
#define UUID_RX "a1000003-414e-494d-554c-410000000001"
#define UUID_XFER "a1000004-414e-494d-554c-410000000001"
#define UUID_INFO "a1000005-414e-494d-554c-410000000001"

#define MAX_PATH 256
#define MAX_DEV 64

typedef struct
{
  DBusConnection *conn;
  char dev_path[MAX_PATH];
  char tx_path[MAX_PATH];
  char rx_path[MAX_PATH];
  char xfer_path[MAX_PATH];
  char info_path[MAX_PATH];
  uint16_t mtu;
  bool notify_on;
} animula_ble_ctx;

typedef struct
{
  char path[MAX_PATH];
  char addr[32];
  char name[96];
  int16_t rssi;
  bool has_rssi;
  bool connected;
  bool has_animula_uuid;
} dev_entry_t;

static char g_err[256];

static void set_err (const char *fmt, ...)
{
  va_list ap;

  va_start (ap, fmt);
  (void)vsnprintf (g_err, sizeof (g_err), fmt, ap);
  va_end (ap);
}

const char *animula_ble_last_error (void)
{
  return g_err;
}

static int64_t now_ms (void)
{
  struct timespec ts;

  (void)clock_gettime (CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void sleep_ms (int ms)
{
  struct timespec ts;

  if (ms <= 0)
    return;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (long)(ms % 1000) * 1000000L;
  (void)nanosleep (&ts, NULL);
}

static bool str_eq_ci (const char *a, const char *b)
{
  if (!a || !b)
    return false;
  while (*a && *b)
  {
    if (tolower ((unsigned char)*a) != tolower ((unsigned char)*b))
      return false;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static void copy_str (char *dst, size_t cap, const char *src)
{
  if (cap == 0u)
    return;
  if (!src)
  {
    dst[0] = '\0';
    return;
  }
  (void)snprintf (dst, cap, "%s", src);
}

static DBusConnection *open_bus (void)
{
  DBusError err;
  DBusConnection *conn;

  dbus_error_init (&err);
  conn = dbus_bus_get_private (DBUS_BUS_SYSTEM, &err);
  if (dbus_error_is_set (&err))
  {
    set_err ("system D-Bus connect failed: %s", err.message);
    dbus_error_free (&err);
    return NULL;
  }
  if (!conn)
  {
    set_err ("system D-Bus connect returned NULL");
    return NULL;
  }
  dbus_connection_set_exit_on_disconnect (conn, FALSE);
  return conn;
}

static void close_bus (DBusConnection *conn)
{
  if (!conn)
    return;
  dbus_connection_close (conn);
  dbus_connection_unref (conn);
}

static DBusMessage *get_managed_objects (DBusConnection *conn)
{
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;

  msg = dbus_message_new_method_call (BLUEZ_BUS, "/", IFACE_OBJMGR,
                                      "GetManagedObjects");
  if (!msg)
  {
    set_err ("out of memory allocating GetManagedObjects");
    return NULL;
  }
  dbus_error_init (&err);
  reply = dbus_connection_send_with_reply_and_block (conn, msg, 5000, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    set_err ("GetManagedObjects failed: %s", err.message);
    dbus_error_free (&err);
    return NULL;
  }
  return reply;
}

static bool find_adapter (DBusConnection *conn, char out_path[MAX_PATH])
{
  DBusMessage *reply = get_managed_objects (conn);
  DBusMessageIter root, entry;
  bool found = false;

  if (!reply)
    return false;

  if (dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_ARRAY)
  {
    dbus_message_iter_recurse (&root, &entry);
    while (dbus_message_iter_get_arg_type (&entry) == DBUS_TYPE_DICT_ENTRY)
    {
      DBusMessageIter kv, ifaces, iface_ent;
      const char *obj_path = NULL;

      dbus_message_iter_recurse (&entry, &kv);
      dbus_message_iter_get_basic (&kv, &obj_path);
      dbus_message_iter_next (&kv);
      dbus_message_iter_recurse (&kv, &ifaces);
      while (dbus_message_iter_get_arg_type (&ifaces) == DBUS_TYPE_DICT_ENTRY)
      {
        const char *iface_name = NULL;
        dbus_message_iter_recurse (&ifaces, &iface_ent);
        dbus_message_iter_get_basic (&iface_ent, &iface_name);
        if (iface_name && strcmp (iface_name, IFACE_ADAPTER) == 0)
        {
          copy_str (out_path, MAX_PATH, obj_path);
          found = true;
          break;
        }
        dbus_message_iter_next (&ifaces);
      }
      if (found)
        break;
      dbus_message_iter_next (&entry);
    }
  }

  dbus_message_unref (reply);
  if (!found)
    set_err ("no Bluetooth adapter found under org.bluez");
  return found;
}

static bool call_simple_void (DBusConnection *conn, const char *path,
                              const char *iface, const char *method,
                              int timeout_ms, const char *ignore_err)
{
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;

  msg = dbus_message_new_method_call (BLUEZ_BUS, path, iface, method);
  if (!msg)
    return false;
  dbus_error_init (&err);
  reply
    = dbus_connection_send_with_reply_and_block (conn, msg, timeout_ms, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    bool ok = (ignore_err && err.name && strcmp (err.name, ignore_err) == 0);
    if (!ok)
      set_err ("%s.%s failed: %s", iface, method, err.message);
    dbus_error_free (&err);
    return ok;
  }
  if (reply)
    dbus_message_unref (reply);
  return true;
}

static bool set_le_discovery_filter (DBusConnection *conn,
                                     const char *adapter_path)
{
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;
  DBusMessageIter args, dict, ent, var;
  const char *key = "Transport";
  const char *val = "le";

  msg = dbus_message_new_method_call (BLUEZ_BUS, adapter_path, IFACE_ADAPTER,
                                      "SetDiscoveryFilter");
  if (!msg)
    return false;
  dbus_message_iter_init_append (msg, &args);
  dbus_message_iter_open_container (&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
  dbus_message_iter_open_container (&dict, DBUS_TYPE_DICT_ENTRY, NULL, &ent);
  dbus_message_iter_append_basic (&ent, DBUS_TYPE_STRING, &key);
  dbus_message_iter_open_container (&ent, DBUS_TYPE_VARIANT, "s", &var);
  dbus_message_iter_append_basic (&var, DBUS_TYPE_STRING, &val);
  dbus_message_iter_close_container (&ent, &var);
  dbus_message_iter_close_container (&dict, &ent);
  dbus_message_iter_close_container (&args, &dict);

  dbus_error_init (&err);
  reply = dbus_connection_send_with_reply_and_block (conn, msg, 3000, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    /* Non-fatal: continue scanning even if adapter rejects filter. */
    dbus_error_free (&err);
    return false;
  }
  if (reply)
    dbus_message_unref (reply);
  return true;
}

static void parse_device_props (DBusMessageIter *props, dev_entry_t *d)
{
  DBusMessageIter pent;

  dbus_message_iter_recurse (props, &pent);
  while (dbus_message_iter_get_arg_type (&pent) == DBUS_TYPE_DICT_ENTRY)
  {
    DBusMessageIter pkv, var;
    const char *key = NULL;

    dbus_message_iter_recurse (&pent, &pkv);
    dbus_message_iter_get_basic (&pkv, &key);
    dbus_message_iter_next (&pkv);
    dbus_message_iter_recurse (&pkv, &var);

    if (key && strcmp (key, "Address") == 0
        && dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_STRING)
    {
      const char *s = NULL;
      dbus_message_iter_get_basic (&var, &s);
      copy_str (d->addr, sizeof (d->addr), s);
    }
    else if (key && (strcmp (key, "Name") == 0 || strcmp (key, "Alias") == 0)
             && dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_STRING)
    {
      const char *s = NULL;
      dbus_message_iter_get_basic (&var, &s);
      if (d->name[0] == '\0' || strcmp (key, "Name") == 0)
        copy_str (d->name, sizeof (d->name), s);
    }
    else if (key && strcmp (key, "RSSI") == 0
             && dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_INT16)
    {
      dbus_int16_t rssi = 0;
      dbus_message_iter_get_basic (&var, &rssi);
      d->rssi = rssi;
      d->has_rssi = true;
    }
    else if (key && strcmp (key, "Connected") == 0
             && dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_BOOLEAN)
    {
      dbus_bool_t c = FALSE;
      dbus_message_iter_get_basic (&var, &c);
      d->connected = (c != FALSE);
    }
    else if (key && strcmp (key, "UUIDs") == 0
             && dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_ARRAY)
    {
      DBusMessageIter uent;
      dbus_message_iter_recurse (&var, &uent);
      while (dbus_message_iter_get_arg_type (&uent) == DBUS_TYPE_STRING)
      {
        const char *u = NULL;
        dbus_message_iter_get_basic (&uent, &u);
        if (str_eq_ci (u, UUID_SVC))
          d->has_animula_uuid = true;
        dbus_message_iter_next (&uent);
      }
    }

    dbus_message_iter_next (&pent);
  }
}

static size_t collect_devices (DBusConnection *conn, dev_entry_t *out,
                               size_t cap)
{
  DBusMessage *reply = get_managed_objects (conn);
  DBusMessageIter root, entry;
  size_t count = 0u;

  if (!reply)
    return 0u;

  if (dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_ARRAY)
  {
    dbus_message_iter_recurse (&root, &entry);
    while (count < cap
           && dbus_message_iter_get_arg_type (&entry) == DBUS_TYPE_DICT_ENTRY)
    {
      DBusMessageIter kv, ifaces, iface_ent;
      const char *obj_path = NULL;

      dbus_message_iter_recurse (&entry, &kv);
      dbus_message_iter_get_basic (&kv, &obj_path);
      dbus_message_iter_next (&kv);
      dbus_message_iter_recurse (&kv, &ifaces);
      while (dbus_message_iter_get_arg_type (&ifaces) == DBUS_TYPE_DICT_ENTRY)
      {
        const char *iface_name = NULL;
        dbus_message_iter_recurse (&ifaces, &iface_ent);
        dbus_message_iter_get_basic (&iface_ent, &iface_name);
        if (iface_name && strcmp (iface_name, IFACE_DEVICE) == 0)
        {
          dev_entry_t *d = &out[count];
          memset (d, 0, sizeof (*d));
          copy_str (d->path, sizeof (d->path), obj_path);
          dbus_message_iter_next (&iface_ent);
          parse_device_props (&iface_ent, d);
          count++;
          break;
        }
        dbus_message_iter_next (&ifaces);
      }
      dbus_message_iter_next (&entry);
    }
  }

  dbus_message_unref (reply);
  return count;
}

static bool is_animula_device (const dev_entry_t *d)
{
  return d->has_animula_uuid;
}

static void append_sexp_str (char *out, size_t cap, size_t *pos, const char *s)
{
  if (*pos + 1u < cap)
    out[(*pos)++] = '"';
  while (s && *s && *pos + 2u < cap)
  {
    if (*s == '"' || *s == '\\')
      out[(*pos)++] = '\\';
    out[(*pos)++] = *s++;
  }
  if (*pos + 1u < cap)
    out[(*pos)++] = '"';
  out[*pos] = '\0';
}

int animula_ble_scan (int timeout_ms, int show_all, char *out_buf,
                      size_t out_cap)
{
  DBusConnection *conn;
  char adapter[MAX_PATH];
  dev_entry_t devs[MAX_DEV];
  size_t count = 0u;
  size_t i;
  size_t pos = 0u;
  int64_t deadline;
  bool started;

  if (!out_buf || out_cap < 4u)
  {
    set_err ("invalid scan output buffer");
    return -1;
  }
  out_buf[0] = '\0';
  if (timeout_ms <= 0)
    timeout_ms = 5000;

  conn = open_bus ();
  if (!conn)
    return -1;
  if (!find_adapter (conn, adapter))
  {
    close_bus (conn);
    return -1;
  }

  (void)set_le_discovery_filter (conn, adapter);
  started = call_simple_void (conn, adapter, IFACE_ADAPTER, "StartDiscovery",
                              3000, "org.bluez.Error.InProgress");
  if (!started)
  {
    close_bus (conn);
    return -1;
  }

  deadline = now_ms () + timeout_ms;
  while (now_ms () < deadline)
  {
    sleep_ms (250);
    count = collect_devices (conn, devs, MAX_DEV);
  }

  (void)call_simple_void (conn, adapter, IFACE_ADAPTER, "StopDiscovery", 2000,
                          "org.bluez.Error.Failed");
  close_bus (conn);

  out_buf[pos++] = '(';
  out_buf[pos] = '\0';
  for (i = 0u; i < count; i++)
  {
    const dev_entry_t *d = &devs[i];
    if (!show_all && !is_animula_device (d))
      continue;
    if (d->addr[0] == '\0')
      continue;
    if (pos + 128u >= out_cap)
      break;
    pos += (size_t)snprintf (out_buf + pos, out_cap - pos, "%s((addr . ",
                             (pos > 1u) ? " " : "");
    append_sexp_str (out_buf, out_cap, &pos, d->addr);
    pos += (size_t)snprintf (out_buf + pos, out_cap - pos, ") (name . ");
    append_sexp_str (out_buf, out_cap, &pos, d->name);
    if (d->has_rssi)
      pos += (size_t)snprintf (out_buf + pos, out_cap - pos,
                               ") (rssi . %d) (connected . %s))", (int)d->rssi,
                               d->connected ? "#t" : "#f");
    else
      pos
        += (size_t)snprintf (out_buf + pos, out_cap - pos,
                             ") (connected . %s))", d->connected ? "#t" : "#f");
  }
  if (pos + 1u < out_cap)
  {
    out_buf[pos++] = ')';
    out_buf[pos] = '\0';
  }
  return 0;
}

static bool get_bool_prop (DBusConnection *conn, const char *path,
                           const char *iface, const char *prop, bool *out)
{
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;
  DBusMessageIter root, var;
  dbus_bool_t val = FALSE;

  msg = dbus_message_new_method_call (BLUEZ_BUS, path, IFACE_PROPS, "Get");
  if (!msg)
    return false;
  dbus_message_append_args (msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING,
                            &prop, DBUS_TYPE_INVALID);
  dbus_error_init (&err);
  reply = dbus_connection_send_with_reply_and_block (conn, msg, 3000, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    dbus_error_free (&err);
    return false;
  }
  if (reply && dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_VARIANT)
  {
    dbus_message_iter_recurse (&root, &var);
    if (dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_BOOLEAN)
    {
      dbus_message_iter_get_basic (&var, &val);
      *out = (val != FALSE);
      dbus_message_unref (reply);
      return true;
    }
  }
  if (reply)
    dbus_message_unref (reply);
  return false;
}

static bool get_u16_prop (DBusConnection *conn, const char *path,
                          const char *iface, const char *prop, uint16_t *out)
{
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;
  DBusMessageIter root, var;
  dbus_uint16_t val = 0u;

  msg = dbus_message_new_method_call (BLUEZ_BUS, path, IFACE_PROPS, "Get");
  if (!msg)
    return false;
  dbus_message_append_args (msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING,
                            &prop, DBUS_TYPE_INVALID);
  dbus_error_init (&err);
  reply = dbus_connection_send_with_reply_and_block (conn, msg, 3000, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    dbus_error_free (&err);
    return false;
  }
  if (reply && dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_VARIANT)
  {
    dbus_message_iter_recurse (&root, &var);
    if (dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_UINT16)
    {
      dbus_message_iter_get_basic (&var, &val);
      *out = val;
      dbus_message_unref (reply);
      return true;
    }
  }
  if (reply)
    dbus_message_unref (reply);
  return false;
}

static bool find_target_device (DBusConnection *conn, const char *addr,
                                dev_entry_t *out)
{
  dev_entry_t devs[MAX_DEV];
  size_t count = collect_devices (conn, devs, MAX_DEV);
  size_t i;

  for (i = 0u; i < count; i++)
  {
    if (addr && addr[0] != '\0')
    {
      if (str_eq_ci (devs[i].addr, addr))
      {
        *out = devs[i];
        return true;
      }
    }
    else if (is_animula_device (&devs[i]))
    {
      *out = devs[i];
      return true;
    }
  }
  return false;
}

static bool resolve_gatt_chars (animula_ble_ctx *ctx)
{
  DBusMessage *reply = get_managed_objects (ctx->conn);
  DBusMessageIter root, entry;
  size_t dev_len = strlen (ctx->dev_path);

  if (!reply)
    return false;

  if (dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_ARRAY)
  {
    dbus_message_iter_recurse (&root, &entry);
    while (dbus_message_iter_get_arg_type (&entry) == DBUS_TYPE_DICT_ENTRY)
    {
      DBusMessageIter kv, ifaces, iface_ent;
      const char *obj_path = NULL;

      dbus_message_iter_recurse (&entry, &kv);
      dbus_message_iter_get_basic (&kv, &obj_path);
      if (obj_path && strncmp (obj_path, ctx->dev_path, dev_len) == 0
          && obj_path[dev_len] == '/')
      {
        dbus_message_iter_next (&kv);
        dbus_message_iter_recurse (&kv, &ifaces);
        while (dbus_message_iter_get_arg_type (&ifaces) == DBUS_TYPE_DICT_ENTRY)
        {
          const char *iface_name = NULL;
          dbus_message_iter_recurse (&ifaces, &iface_ent);
          dbus_message_iter_get_basic (&iface_ent, &iface_name);
          if (iface_name && strcmp (iface_name, IFACE_GATT_CHAR) == 0)
          {
            DBusMessageIter pent;
            dbus_message_iter_next (&iface_ent);
            dbus_message_iter_recurse (&iface_ent, &pent);
            while (dbus_message_iter_get_arg_type (&pent)
                   == DBUS_TYPE_DICT_ENTRY)
            {
              DBusMessageIter pkv, var;
              const char *key = NULL;
              dbus_message_iter_recurse (&pent, &pkv);
              dbus_message_iter_get_basic (&pkv, &key);
              if (key && strcmp (key, "UUID") == 0)
              {
                const char *u = NULL;
                dbus_message_iter_next (&pkv);
                dbus_message_iter_recurse (&pkv, &var);
                if (dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_STRING)
                {
                  dbus_message_iter_get_basic (&var, &u);
                  if (str_eq_ci (u, UUID_TX))
                    copy_str (ctx->tx_path, sizeof (ctx->tx_path), obj_path);
                  else if (str_eq_ci (u, UUID_RX))
                    copy_str (ctx->rx_path, sizeof (ctx->rx_path), obj_path);
                  else if (str_eq_ci (u, UUID_XFER))
                    copy_str (ctx->xfer_path, sizeof (ctx->xfer_path),
                              obj_path);
                  else if (str_eq_ci (u, UUID_INFO))
                    copy_str (ctx->info_path, sizeof (ctx->info_path),
                              obj_path);
                }
              }
              dbus_message_iter_next (&pent);
            }
          }
          dbus_message_iter_next (&ifaces);
        }
      }
      dbus_message_iter_next (&entry);
    }
  }

  dbus_message_unref (reply);
  if (ctx->tx_path[0] == '\0' || ctx->rx_path[0] == '\0'
      || ctx->xfer_path[0] == '\0')
  {
    set_err ("Animula Link GATT characteristics not found on device");
    return false;
  }
  return true;
}

void *animula_ble_connect (const char *addr, int timeout_ms)
{
  animula_ble_ctx *ctx;
  dev_entry_t target;
  char adapter[MAX_PATH];
  char rule[MAX_PATH + 128];
  int64_t deadline;
  bool found;
  bool resolved = false;
  uint16_t mtu = 23u;
  DBusError err;

  if (timeout_ms <= 0)
    timeout_ms = 6000;

  ctx = (animula_ble_ctx *)calloc (1u, sizeof (*ctx));
  if (!ctx)
  {
    set_err ("out of memory allocating BLE context");
    return NULL;
  }
  ctx->mtu = 23u;
  ctx->conn = open_bus ();
  if (!ctx->conn)
  {
    free (ctx);
    return NULL;
  }

  found = find_target_device (ctx->conn, addr, &target);
  if (!found)
  {
    if (!find_adapter (ctx->conn, adapter))
    {
      animula_ble_close (ctx);
      return NULL;
    }
    (void)set_le_discovery_filter (ctx->conn, adapter);
    if (!call_simple_void (ctx->conn, adapter, IFACE_ADAPTER, "StartDiscovery",
                           3000, "org.bluez.Error.InProgress"))
    {
      animula_ble_close (ctx);
      return NULL;
    }
    deadline = now_ms () + timeout_ms;
    while (now_ms () < deadline && !found)
    {
      sleep_ms (250);
      found = find_target_device (ctx->conn, addr, &target);
    }
    (void)call_simple_void (ctx->conn, adapter, IFACE_ADAPTER, "StopDiscovery",
                            2000, "org.bluez.Error.Failed");
  }

  if (!found)
  {
    set_err ((addr && addr[0] != '\0') ? "BLE device %s not found"
                                       : "no Animula/Alonzo BLE device found",
             addr ? addr : "");
    animula_ble_close (ctx);
    return NULL;
  }

  copy_str (ctx->dev_path, sizeof (ctx->dev_path), target.path);

  if (!target.connected)
  {
    if (!call_simple_void (ctx->conn, ctx->dev_path, IFACE_DEVICE, "Connect",
                           15000, NULL))
    {
      animula_ble_close (ctx);
      return NULL;
    }
  }

  deadline = now_ms () + 8000;
  while (now_ms () < deadline)
  {
    if (get_bool_prop (ctx->conn, ctx->dev_path, IFACE_DEVICE,
                       "ServicesResolved", &resolved)
        && resolved)
      break;
    sleep_ms (150);
  }
  if (!resolved)
  {
    set_err ("GATT services failed to resolve");
    animula_ble_close (ctx);
    return NULL;
  }

  if (!resolve_gatt_chars (ctx))
  {
    animula_ble_close (ctx);
    return NULL;
  }

  if (get_u16_prop (ctx->conn, ctx->tx_path, IFACE_GATT_CHAR, "MTU", &mtu)
      && mtu >= 23u)
    ctx->mtu = mtu;

  (void)snprintf (rule, sizeof (rule),
                  "type='signal',interface='%s',member='PropertiesChanged',"
                  "path_namespace='%s'",
                  IFACE_PROPS, ctx->dev_path);
  dbus_error_init (&err);
  dbus_bus_add_match (ctx->conn, rule, &err);
  if (dbus_error_is_set (&err))
    dbus_error_free (&err);

  if (!call_simple_void (ctx->conn, ctx->tx_path, IFACE_GATT_CHAR,
                         "StartNotify", 3000, "org.bluez.Error.InProgress")
      || !call_simple_void (ctx->conn, ctx->xfer_path, IFACE_GATT_CHAR,
                            "StartNotify", 3000, "org.bluez.Error.InProgress"))
  {
    animula_ble_close (ctx);
    return NULL;
  }
  ctx->notify_on = true;
  dbus_connection_flush (ctx->conn);
  return ctx;
}

int animula_ble_read_info (void *pctx, uint8_t *out_buf, size_t out_cap)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;
  DBusError err;
  DBusMessage *msg;
  DBusMessage *reply;
  DBusMessageIter args, dict, root;
  const uint8_t *data = NULL;
  int n = 0;

  if (!ctx || !out_buf || out_cap == 0u || ctx->info_path[0] == '\0')
  {
    set_err ("Device Info characteristic unavailable");
    return -1;
  }

  msg = dbus_message_new_method_call (BLUEZ_BUS, ctx->info_path,
                                      IFACE_GATT_CHAR, "ReadValue");
  if (!msg)
    return -1;
  dbus_message_iter_init_append (msg, &args);
  dbus_message_iter_open_container (&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
  dbus_message_iter_close_container (&args, &dict);

  dbus_error_init (&err);
  reply
    = dbus_connection_send_with_reply_and_block (ctx->conn, msg, 3000, &err);
  dbus_message_unref (msg);
  if (dbus_error_is_set (&err))
  {
    set_err ("ReadValue failed: %s", err.message);
    dbus_error_free (&err);
    return -1;
  }
  if (reply && dbus_message_iter_init (reply, &root)
      && dbus_message_iter_get_arg_type (&root) == DBUS_TYPE_ARRAY)
  {
    DBusMessageIter arr;
    dbus_message_iter_recurse (&root, &arr);
    if (dbus_message_iter_get_arg_type (&arr) == DBUS_TYPE_BYTE)
    {
      dbus_message_iter_get_fixed_array (&arr, &data, &n);
      if (n < 0)
        n = 0;
      if ((size_t)n > out_cap)
        n = (int)out_cap;
      if (n > 0)
        memcpy (out_buf, data, (size_t)n);
    }
  }
  if (reply)
    dbus_message_unref (reply);
  return n;
}

static int write_char_chunked (animula_ble_ctx *ctx, const char *path,
                               const uint8_t *buf, size_t len)
{
  size_t max_chunk = (ctx->mtu > 3u) ? (size_t)(ctx->mtu - 3u) : 20u;
  size_t off = 0u;

  while (off < len)
  {
    size_t chunk = len - off;
    const uint8_t *ptr = buf + off;
    DBusError err;
    DBusMessage *msg;
    DBusMessage *reply;
    DBusMessageIter args, arr, dict;

    if (chunk > max_chunk)
      chunk = max_chunk;

    msg = dbus_message_new_method_call (BLUEZ_BUS, path, IFACE_GATT_CHAR,
                                        "WriteValue");
    if (!msg)
      return -1;
    dbus_message_iter_init_append (msg, &args);
    dbus_message_iter_open_container (&args, DBUS_TYPE_ARRAY, "y", &arr);
    dbus_message_iter_append_fixed_array (&arr, DBUS_TYPE_BYTE, &ptr,
                                          (int)chunk);
    dbus_message_iter_close_container (&args, &arr);
    dbus_message_iter_open_container (&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container (&args, &dict);

    dbus_error_init (&err);
    reply
      = dbus_connection_send_with_reply_and_block (ctx->conn, msg, 5000, &err);
    dbus_message_unref (msg);
    if (dbus_error_is_set (&err))
    {
      set_err ("WriteValue failed: %s", err.message);
      dbus_error_free (&err);
      return -1;
    }
    if (reply)
      dbus_message_unref (reply);
    off += chunk;
  }
  return 0;
}

int animula_ble_write_console (void *pctx, const uint8_t *buf, size_t len)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;

  if (!ctx || (!buf && len > 0u))
    return -1;
  return write_char_chunked (ctx, ctx->rx_path, buf, len);
}

int animula_ble_write_xfer (void *pctx, const uint8_t *buf, size_t len)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;

  if (!ctx || (!buf && len > 0u))
    return -1;
  return write_char_chunked (ctx, ctx->xfer_path, buf, len);
}

static int extract_value_bytes (DBusMessage *msg, uint8_t *out_buf,
                                size_t out_cap)
{
  DBusMessageIter args, dict, ent;
  const char *iface = NULL;

  if (!dbus_message_iter_init (msg, &args)
      || dbus_message_iter_get_arg_type (&args) != DBUS_TYPE_STRING)
    return 0;
  dbus_message_iter_get_basic (&args, &iface);
  if (!iface || strcmp (iface, IFACE_GATT_CHAR) != 0)
    return 0;

  if (!dbus_message_iter_next (&args)
      || dbus_message_iter_get_arg_type (&args) != DBUS_TYPE_ARRAY)
    return 0;
  dbus_message_iter_recurse (&args, &ent);
  while (dbus_message_iter_get_arg_type (&ent) == DBUS_TYPE_DICT_ENTRY)
  {
    const char *key = NULL;
    DBusMessageIter var, arr;

    dbus_message_iter_recurse (&ent, &dict);
    dbus_message_iter_get_basic (&dict, &key);
    if (key && strcmp (key, "Value") == 0)
    {
      dbus_message_iter_next (&dict);
      if (dbus_message_iter_get_arg_type (&dict) == DBUS_TYPE_VARIANT)
      {
        dbus_message_iter_recurse (&dict, &var);
        if (dbus_message_iter_get_arg_type (&var) == DBUS_TYPE_ARRAY)
        {
          dbus_message_iter_recurse (&var, &arr);
          if (dbus_message_iter_get_arg_type (&arr) == DBUS_TYPE_BYTE)
          {
            const uint8_t *data = NULL;
            int n = 0;
            dbus_message_iter_get_fixed_array (&arr, &data, &n);
            if (n > 0)
            {
              if ((size_t)n > out_cap)
                n = (int)out_cap;
              memcpy (out_buf, data, (size_t)n);
              return n;
            }
          }
        }
      }
    }
    dbus_message_iter_next (&ent);
  }
  return 0;
}

int animula_ble_poll (void *pctx, int timeout_ms, int *out_chan,
                      uint8_t *out_buf, size_t out_cap)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;
  int64_t deadline;

  if (!ctx || !out_chan || !out_buf || out_cap == 0u)
    return -1;

  *out_chan = 0;
  if (timeout_ms < 0)
    timeout_ms = 0;
  deadline = now_ms () + timeout_ms;

  for (;;)
  {
    DBusMessage *msg = dbus_connection_pop_message (ctx->conn);
    if (msg)
    {
      if (dbus_message_is_signal (msg, IFACE_PROPS, "PropertiesChanged"))
      {
        const char *path = dbus_message_get_path (msg);
        int chan = 0;
        if (path && strcmp (path, ctx->tx_path) == 0)
          chan = ANIMULA_BLE_CHAN_TX;
        else if (path && strcmp (path, ctx->xfer_path) == 0)
          chan = ANIMULA_BLE_CHAN_XFER;

        if (chan != 0)
        {
          int n = extract_value_bytes (msg, out_buf, out_cap);
          dbus_message_unref (msg);
          if (n > 0)
          {
            *out_chan = chan;
            return n;
          }
          continue;
        }
      }
      dbus_message_unref (msg);
      continue;
    }

    {
      int64_t rem = deadline - now_ms ();
      if (rem <= 0)
        return 0;
      if (!dbus_connection_read_write (ctx->conn, (int)rem))
      {
        set_err ("D-Bus connection closed");
        return -1;
      }
    }
  }
}

int animula_ble_disconnect (void *pctx)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;

  if (!ctx)
    return -1;
  if (ctx->notify_on)
  {
    (void)call_simple_void (ctx->conn, ctx->tx_path, IFACE_GATT_CHAR,
                            "StopNotify", 2000, NULL);
    (void)call_simple_void (ctx->conn, ctx->xfer_path, IFACE_GATT_CHAR,
                            "StopNotify", 2000, NULL);
    ctx->notify_on = false;
  }
  if (ctx->dev_path[0] != '\0')
  {
    if (!call_simple_void (ctx->conn, ctx->dev_path, IFACE_DEVICE, "Disconnect",
                           3000, NULL))
      return -1;
  }
  return 0;
}

void animula_ble_close (void *pctx)
{
  animula_ble_ctx *ctx = (animula_ble_ctx *)pctx;

  if (!ctx)
    return;
  if (ctx->conn && ctx->notify_on)
  {
    (void)call_simple_void (ctx->conn, ctx->tx_path, IFACE_GATT_CHAR,
                            "StopNotify", 1000, NULL);
    (void)call_simple_void (ctx->conn, ctx->xfer_path, IFACE_GATT_CHAR,
                            "StopNotify", 1000, NULL);
    ctx->notify_on = false;
  }
  close_bus (ctx->conn);
  free (ctx);
}

int animula_ble_disconnect_addr (const char *addr)
{
  DBusConnection *conn = open_bus ();
  dev_entry_t target;
  bool ok;

  if (!conn)
    return -1;
  if (!find_target_device (conn, addr, &target))
  {
    set_err ("device not found");
    close_bus (conn);
    return -1;
  }
  ok = call_simple_void (conn, target.path, IFACE_DEVICE, "Disconnect", 3000,
                         NULL);
  close_bus (conn);
  return ok ? 0 : -1;
}
