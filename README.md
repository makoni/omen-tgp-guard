# omen-tgp-guard

A Linux kernel module that unlocks the GPU power limit on the **HP OMEN MAX 16**
(board `8D87`, AMD configuration) from the firmware-locked **80 W to 175 W**, with
a safety design that fails closed.

Measured on `llama-bench` (Qwen3.8-27B, 51–77 samples per phase, 2026-08-18):

|                  | locked   | unlocked | change |
|------------------|----------|----------|--------|
| power, average   | 79.4 W   | 169.7 W  |        |
| power, peak      | 80.9 W   | 174.7 W  |        |
| SM clock         | 1426 MHz | 2141 MHz | +50%   |
| temperature, max | 64 °C    | 80 °C    |        |
| prompt, pp512    | 697.5    | 1020.3   | +46%   |
| generation, tg512| 20.75    | 31.18    | +50%   |

The gain is real work, not a synthetic score: local LLM inference went from
20.8 to 31.2 tokens per second on the same model and quant.

## Why this exists

Community solutions for this family write the two HP WMI flags `CTGP` and `DTGP`
and stop there. On `8D87` that does nothing — I measured four runs with zero
watts of difference while the firmware happily accepted the flags and read them
back as set.

The missing piece is the **order**, and specifically a first step that looks like
a read:

```
1. WMI 0x10  read fan count      <- the step everyone skips
2. WMI 0x1a  thermal profile {0xFF, 0x31}
3. WMI 0x22  flags CTGP=1 DTGP=1
```

Command `0x10` returns a fan count nobody needs. What matters is the call itself:
in mainline `hp-wmi` the same function is named
`hp_wmi_get_fan_count_userdefine_trigger`, and the word *trigger* is the clue —
the access has a side effect in the EC. Skip it and nothing moves, no matter what
you send afterwards. The lesson was to look at what a command *does*, not at what
it returns.

Step 2 is needed because `8D87` is absent from mainline's board tables (`8D41` is
there). On boards the kernel already knows, it sets `NPCF.MODE` itself, which is
why adding the flags was enough for them and not for us.

## Safety design

Unlocking a 175 W envelope on a laptop is not free. The GPU reached 80 °C in 75
seconds of load, so this ships with a guard, not just a switch.

The problem: the kernel cannot read the GPU temperature on this machine. The
proprietary NVIDIA driver exposes neither `hwmon` nor a thermal zone; the value
is only available through NVML in userspace. So measurement has to happen
outside the kernel.

The known community approach put the *enforcement* outside too, and that fails
open: the daemon dies, the card stays unlocked at 175 W, and nobody finds out.

Here it is inverted — **userspace measures, the kernel disarms**:

- the module requires a heartbeat; if it goes stale (default 5 s), the kernel
  clears the flags itself;
- the flags are cleared early in shutdown, when the service stops, so the unlock
  is not left armed on the way into S5 — a delay here let it survive into the next
  boot for a week, see docs/S5-SAFETY.md;
- a reboot notifier in the module clears them too, as belt-and-braces for a
  hand-loaded module with no service running;
- arming is refused unless a fresh heartbeat is present;
- the supervisor stops feeding the heartbeat above 92 °C or on battery, and has
  no path to force the unlock;
- the board is checked by DMI, and the module refuses to load on anything else.

Whatever kills the supervisor — a crash, a hung `nvidia-smi`, systemd giving up,
someone killing the process — the kernel takes the unlock down.

The flags stay armed continuously rather than being toggled by load. They raise
the budget ceiling, not the draw: idle consumption with the flags set is 8.6 W,
the same as locked. The card decides when to use the headroom.

## Read this before you use it

**[docs/S5-SAFETY.md](docs/S5-SAFETY.md) describes a hardware-damage hazard** on
this exact board, and it is not this project's discovery — see Credits. Short
version: on `poweroff` the module is not unloaded, so the flags can go into S5
still armed, and a USB device on the S5-powered `XHC4` controller can hold the
machine in an incomplete soft-off with the GPU rail live. Bag the laptop, unplug
AC, and a 175 W envelope is running on battery with no useful cooling.

The module registers a reboot notifier and clears the flags on poweroff, reboot
and halt, deciding from the firmware state rather than its own — that is the
primary protection, and it depends on neither systemd nor the work queue. The
systemd unit clearing the flags when it stops remains as a second layer. The
watchdog is *not* protection here: at shutdown the work queue may never run.
Emergency paths that skip notifiers (`kexec`, sysrq-b, a panic) are not covered by
anything, and the `XHC4` half is board behaviour no module can fix.

## Do you even need this?

Possibly not. `8D87` was added to mainline `hp-wmi` on 2026-04-10, so kernel 7.1
and later may handle this natively. This module exists because I did not want to
wait — it runs on Ubuntu with kernel 7.0.

## Install

Requires kernel headers, and on a Secure Boot machine a MOK key to sign the
module.

```sh
git clone git@github.com:makoni/omen-tgp-guard.git
cd omen-tgp-guard
sudo ./service/install.sh
```

`install.sh` generates the systemd unit with the real project path, enables it,
starts it and prints the resulting state. The module is built and signed on
service start by `service/ensure-module`, so a kernel upgrade repairs itself
instead of leaving a stale `.ko` behind.

To build and reload by hand during development:

```sh
sudo ./reload.sh
```

To remove:

```sh
sudo systemctl disable --now omen-tgp-supervisor
```

## Interface

`/sys/kernel/omen_tgp_guard/`

| file        | mode | meaning                                                        |
|-------------|------|----------------------------------------------------------------|
| `heartbeat` | w    | any write extends the deadline; fed every `timeout_ms / 2`      |
| `armed`     | rw   | `1` arms (needs a fresh heartbeat), `0` disarms                 |
| `state`     | r    | state, heartbeat age, timeout, trip counter                     |
| `gpu_modes` | r    | what the firmware currently thinks of `CTGP` / `DTGP`           |

Module parameters:

| parameter           | default | meaning                                              |
|---------------------|---------|------------------------------------------------------|
| `timeout_ms`        | 5000    | how long without a heartbeat before disarming        |
| `thermal_profile`   | 0x31    | profile sent before arming; `0` skips the step        |
| `force_unsupported` | N       | load on an unvalidated board (unsafe)                |

## Scope

Validated on exactly one machine: HP OMEN MAX 16 (`8D87`, Ryzen AI 9 HX 375 +
Radeon 890M + RTX 5080 Laptop), BIOS F.07, Ubuntu, kernel 7.0. `8D87` also ships
in Intel configurations, which I have not looked at. The DMI check will stop the
module on anything else on purpose.

Tests under `test-*.sh` are the ones I used while working this out — sustained
load, watchdog trip, fan behaviour. They expect a local `llama.cpp` build and a
model; override `LLAMA` and `MODEL` to point at your own.

Code comments are in Russian. The reasoning, the dead ends and the measurements
all live in the header of `src/omen_tgp_guard.c`, which is the real
documentation of this project.

## Credits

This work started from **[IzzieBoopers/5080-Unlock_Linux](https://github.com/IzzieBoopers/5080-Unlock_Linux)**,
which I used as the reference for the HP WMI sequence. My module is a separate
implementation with a different safety model, not a fork.

I reported four findings back to that project in
[issue #5](https://github.com/IzzieBoopers/5080-Unlock_Linux/issues/5), all of
which were fixed upstream:

- `HP_GPU_ATIF_AFNC_PATH` resolves to the AMD iGPU on `8D87`, not the NVIDIA GPU;
- the second payload byte is `DTGP` in firmware, not `PPAB`;
- the fourth byte (`slowdown_temp`) is never read or written by `GC21`/`GC22`;
- the `0x10` trigger has to come before the flags.

The S5 hazard in `docs/S5-SAFETY.md` goes the other way: that is **their**
finding, on the same board, which I have documented here because it applies to
this module too.

## License

GPL-2.0-only. Full text in [LICENSE](LICENSE).
