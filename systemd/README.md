# systemd integration for animula-boom

This directory provides the boot-time loader unit and configuration template for
`animula_boom.ko`.

Model packages and policy `.lef` files are distributed, verified, and updated
independently:

- **Model package** (weights + plan): streamed via `/dev/animula-boom-model`
  (`open`/`write`/`close`; no `ioctl`).
- **Policy `.lef`**: written in a single `write()` via `/dev/animula-boom-ctl`.
- **Hot reload**: `systemctl reload animula-boom` RCU-swaps the configured model
  and/or policy without unloading the kernel module.

## Install

Build the zero-dependency loader CLI:

```sh
make boomctl
```

Install the binary, helper script, configuration, and unit:

```sh
install -Dm0755 build/boomctl/boomctl /usr/sbin/boomctl
install -Dm0755 scripts/animula-boom-start.sh /usr/libexec/animula-boom/animula-boom-start.sh
install -Dm0640 systemd/animula-boom.conf /etc/animula-boom/animula-boom.conf
install -Dm0644 systemd/animula-boom.service /etc/systemd/system/animula-boom.service
systemctl daemon-reload
```

Edit `/etc/animula-boom/animula-boom.conf` to point `BOOM_POLICY` (and
optionally `BOOM_MODEL`) at your signed artifacts, then enable and start:

```sh
systemctl enable --now animula-boom.service
```

## Operations

- Check module status and counters:
  ```sh
  boomctl status
  boomctl query '(status)'
  ```
- Hot-swap policy or model without unloading `animula_boom.ko`:
  ```sh
  systemctl reload animula-boom.service
  ```
- For development or S-expression scripting on hosts with Guile 3 installed, see
  `scripts/animula-boom-ctl.scm`.
