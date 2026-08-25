# The unlock can survive poweroff

**This is a hardware-damage hazard, not a convenience note.** Read it before you
use this module on a laptop you close, bag, and unplug from AC.

## Credit where it belongs

This is not my finding. The author of
[5080-Unlock_Linux](https://github.com/IzzieBoopers/5080-Unlock_Linux)
documented it in
[their docs/S5-SAFETY.md](https://github.com/IzzieBoopers/5080-Unlock_Linux/blob/main/docs/S5-SAFETY.md)
after I opened
[issue #5](https://github.com/IzzieBoopers/5080-Unlock_Linux/issues/5)
about a different bug. It was found on `8D87`, the same board this module targets,
so it applies here in full. This file exists so that a reader of *this* project
does not have to learn about it somewhere else.

## Two failures that stack

**1. The flags can go into S5 still armed.**

On `systemctl poweroff` the kernel module is *not* unloaded, so `guard_exit()`
never runs. Nothing in the module itself writes `CTGP=0 DTGP=0` on the way down.

The firmware holds the **limit**, not the last wattmeter reading — so "the GPU
was idle at 6 W" says nothing about whether the envelope is still armed. The
symptom to look for in the journal is `nvidia-powerd` failing to set the short
timescale limit to zero:

```
nvidia-powerd: ERROR! Error(1f) in setting the short timescale limit (0)
```

That message means the unlock was still armed at shutdown.

**2. `XHC4` can hold the machine in an incomplete soft-off.**

ACPI `XHC4` (on this machine `0000:c5:00.4`, Linux `usb7` and `usb8`) stays
powered in S5. **Any** non-hub USB device on that controller can keep the USB/EC
island alive, and then `_OFF` never runs for the discrete GPU. The chassis sits in
a half-off state: power LED on or cycling, fans in off policy, dGPU rail still
present. The camera and keyboard buses (`XHC0` / `XHC1`) are not affected.

**Together:** close the lid on a machine Linux already called "off", pull AC, and
a 175 W envelope is live on battery with no useful cooling. That can damage the
GPU, the battery and the chassis.

## What protects you here, and what does not

**Covered, two independent layers:**

1. **A reboot notifier in the module.** `register_reboot_notifier()` clears
   `CTGP`/`DTGP` on poweroff, reboot and halt. It depends on neither systemd nor
   the work queue, and it decides from the *firmware* flags rather than from the
   module's own `armed` state — so a module that thinks it is disarmed while the
   flags are set will still clear them. This is the primary protection; see
   `disarm_for_shutdown()`.
2. **`ExecStopPost` in the systemd unit,** which writes `0` to `armed` when the
   service stops. It runs earlier than the notifier and stays as a backstop.

**Not covered — worth knowing:**

- **The watchdog does not help.** It disarms on a stale heartbeat via
  `delayed_work`, but during shutdown the kernel is already tearing down and the
  work queue may never run. A 5-second timeout is an eternity at that point. Do
  not count the watchdog as S5 protection.
- **Emergency paths skip notifiers:** `kexec`, sysrq-b, a panic, or holding the
  power button. Nothing in software helps there.
- **The `XHC4` half is not a software problem at all.** It is board behaviour, and
  no module can fix it.

So one habit still matters: **leave nothing plugged into the `XHC4` ports** before
you close the lid and pack the machine.

To check which controller a port belongs to:

```sh
for h in /sys/bus/pci/devices/*/firmware_node/path; do
    p=$(cat "$h" 2>/dev/null)
    case "$p" in *XHC*) echo "$p -> $(basename "$(dirname "$(dirname "$h")")")";; esac
done
```

Then match the PCI address against `/sys/bus/usb/devices/usb*` to find which
`usbN` numbers are the S5-powered ones, and check whether anything is attached.
