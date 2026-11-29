---
title: Altaid 8800 Emulator — Current Project Spec (Authoritative)
spec_version: 0.1
last_updated: 2026-01-20
status: living-document
---

# Purpose

This document is the **single source of truth** for what this repository’s emulator and tooling **currently** do and promise to users today.

- The **v1.0 aspirations** live in `docs/spec/project_spec_v1.md` (roadmap/target behavior).
- When the repo changes behavior, update **this** document first, then adjust any relevant docs/README snippets.
- Verification lives in `tests/unit/*.spec.c` (preferred), `tests/e2e/*.spec.c`,
  and/or the README “golden path” examples.
- Unit coverage includes serial TX decode (start bit -> emitted byte).
- Unit coverage includes serial RX queue drop behavior when full.
- Unit coverage includes serial init defaults and RX frame timing.
- Unit coverage includes serial RX idle behavior and IRQ latch persistence.
- Unit coverage includes tape lifecycle (init/stop/status) without file I/O.
- Unit coverage includes state I/O header validation (bad magic/version).
- Unit coverage includes CPU opcode micro-tests (small fixed set), including
  the 8080's auxiliary-carry rules, the duplicate undocumented opcodes and
  interrupt acknowledge timing.
- Unit coverage includes the core's batch execution, RX interrupt, timer
  line, TX buffer and trace line format.
- E2E coverage includes `--help` / `--version` exit-0 checks and invalid flag handling.
- Unit coverage includes persistence round-trip for state and RAM via temp files.
- Unit coverage includes tape record/play round-trip with known transcript.
- Unit coverage includes serial output routing invariants for UI separation.

- **Normative language**: “MUST/SHOULD/MAY” is intentional.
- **Scope**: emulator behavior + CLI/TUI/panel + tape + persistence + build/release expectations.
- **Non-goals**: This is not a design doc; it is a behavior contract.

**Project philosophy:** keep the project small and shippable.

**Commit messages:** follow `docs/spec/commit-guidelines.md` when preparing commits.

# Product overview

`altaid-emu` is a userland emulator for the **Altaid 8800** (Intel 8080-class machine).

The emulator has two user interaction modes:

1. **Text mode** (default): serial I/O is regular terminal text; optional **panel snapshots** are printed as text.
2. **Full-screen TUI mode** (`--ui`): split screen with a toggleable **panel** (top) and a **serial terminal** (bottom) plus a **statusline**.

# Build and runtime invariants

## Build

- The project MUST build clean with `-Wall -Wextra -Werror` on GCC and Clang where available.
- The default build MUST be freestanding from non-system dependencies (no third-party libs).
- `make clean && make` MUST produce `./altaid-emu`.

## Host platform support

- The project MUST support **Linux** and **macOS** as first-class host environments.
- The project MAY work on Windows environments, but it MUST NOT require Windows-specific code or special-case behavior to be considered “complete”.
  - If Windows support is desired, the preferred approach is running under a Unix-like compatibility layer rather than adding Windows-only paths.


## Determinism and fidelity

- The emulation core MUST be deterministic with respect to its inputs (ROM, serial input stream, tape image, initial state/RAM image).
- The emulation core MUST NOT directly depend on host wall-clock time, host scheduling, or terminal rendering.
- Host-side “real-time pacing” MAY be enabled, but it MUST be optional and MUST NOT alter the internal tick-based emulation state.

# CLI contract

## Required positional arguments

- `altaid-emu ROMFILE`
  - `ROMFILE` MUST point to a 64KiB ROM image.

## Common options

These options MUST exist and MUST remain stable unless explicitly deprecated in `docs/`:

- `--ui` : enable full-screen TUI mode **only if** output is an interactive TTY.
- `--panel` : start with panel visible (TUI) / enable text snapshots at startup (text mode).
- `--pty` : run in PTY mode (serial I/O connected to a PTY; local terminal becomes view/control UI).
- `--pty-input` : in PTY mode, allow local keyboard input to also feed the emulated serial input.
- `--serial-in <src>` : route emulated UART RX from an explicit source.
  - `stdin` / `-` : read bytes from the process's stdin.
  - `none` : no host serial RX (the UART never delivers bytes from the host).
  - Default: `stdin` when `--headless` without `--pty`, otherwise `none`.
  - The UART delivers a queued byte only when the CPU has interrupts enabled
    (INTE=true).  Bytes arriving during DI sections or pre-EI boot stay
    queued until the ROM is ready, instead of being lost mid-boot.

## Scripted front-panel input (headless)

When `--headless` is in effect and stdin is routed to UART RX (the
default), stdin bytes are parsed for a Ctrl-P (`0x10`) panel-prefix
sequence that fires the same panel-key API the TUI uses:

- `<ctrl-p> 1` .. `<ctrl-p> 8` : press D0 .. D7
- `<ctrl-p> r` : press RUN
- `<ctrl-p> m` : press MODE
- `<ctrl-p> n` : press NEXT
- `<ctrl-p> N` : press D7 + NEXT as a chord (TUI alias)

Every press auto-releases after `--hold` (default 300 ms).

Multi-key chords: send multiple `<ctrl-p> <key>` pairs in one stdin
write.  All presses that arrive in the same poll batch dispatch at
the same emulated tick with the same hold, so the ROM's switch-matrix
scan sees them pressed simultaneously.

Unknown chord bytes are dropped silently.  Binary traffic that
contains `0x10` should use `--pty` instead of `--serial-in stdin` to
avoid the prefix machine eating bytes.

## CPU trace

- `--trace-cpu <file>` writes one line per instruction, before it executes,
  to `<file>` (`-` for stderr):

  ```text
  <tick> PC=hhhh OP=hh A=hh F=hh BC=hhhh DE=hhhh HL=hhhh SP=hhhh
  ```

  `<tick>` is the emulated t-state count in decimal, `OP` the opcode at
  `PC`, and `F` the flag byte as `PUSH PSW` stores it.
- The trace is deterministic for a given ROM and input, so two builds (or
  two implementations) can be compared with `diff`.
- A trace grows by roughly 25 MB per emulated second; pair it with
  `--run-ms`.

## Terminal sizing

- TUI mode MUST size itself from the best available terminal size probe.
- If the probe fails, default MUST be `80x25`.
- `--term-rows` and `--term-cols` MUST override the probed size and MUST take precedence.

## Persistence (state + RAM)

Three long-form, repeatable flags drive persistence:

- `--load <spec>` applies before execution starts.
- `--save <spec>` fires on clean exit.
- `--default <spec>` seeds the path used by Ctrl-P save/load commands.

### Spec grammar

- `state:<file>` — CPU + devices + RAM snapshot.
- `ram:<file>` — full 512 KiB RAM (load requires the file fit; save writes
  exactly 512 KiB).
- `ram@<addr>:<file>` — raw blob, bank 0, starting at `<addr>`.
- `ram@<bank>.<addr>:<file>` — raw blob, `<bank>` in 0..7, starting at `<addr>`.

`<addr>` and `<bank>` accept decimal or `0x`-prefixed hex.

Partial RAM form is **load-only**; `--save ram@...` is rejected at CLI parse.

### Semantics

- “Machine state” MUST include CPU registers/flags, RAM banks, relevant device state (serial RX/TX state, tape transport state if attached), and emulator tick counters required to resume deterministically.
- “Full RAM” MUST include all emulated RAM banks and MUST NOT overwrite ROM.
- A partial RAM load of N bytes at `<bank>.<addr>` MUST overwrite exactly those N bytes and leave the rest of RAM untouched.

## Tape

- `--tape <path>` attaches a tape image.
- `--tape-play` starts playback at tick 0.
- `--tape-rec` starts recording at tick 0.

# Runtime controls (Ctrl-P commands)

The emulator provides a “panel prefix” key chord. When the prefix is seen, the next key is interpreted as a command.

## Panel and UI

- `Ctrl-P p` : toggle panel visibility (upper section)
- `Ctrl-P u` : toggle full-screen UI mode (if interactive TTY)
- `Ctrl-P i` : toggle serial input read-only
- `Ctrl-P t` : toggle PTY local keyboard input (PTY mode)
- `Ctrl-P c` : toggle text panel compact/verbose (text mode)
- `Ctrl-P d` : emit a one-shot panel snapshot (text mode)
- `Ctrl-P h` or `Ctrl-P ?` : show help
- `Ctrl-P Ctrl-R` : reset emulated machine
- `Ctrl-P q` : quit emulator

## Persistence

- `Ctrl-P s` : save full machine state to current state filename
- `Ctrl-P l` : load full machine state from current state filename
- `Ctrl-P f` : prompt to set state filename

The state filename is seeded from `--default state:<file>`, and the RAM
filename from the last `--default ram...` spec.  A partial RAM default
(`--default ram@<bank>.<addr>:<file>`) makes Ctrl-P load write bytes at that
flat offset instead of a full-RAM restore.

- `Ctrl-P b` : save RAM banks to current RAM filename
- `Ctrl-P g` : load RAM banks from current RAM filename
- `Ctrl-P M` : prompt to set RAM filename

## Tape transport

- `Ctrl-P a` : prompt to set/attach tape filename
- `Ctrl-P P` : play
- `Ctrl-P R` : record
- `Ctrl-P K` : stop
- `Ctrl-P W` : rewind
- `Ctrl-P J` : fast-forward 10s
- `Ctrl-P V` : save tape image now

# TUI behavior contract

- When TUI mode is active:
  - The **statusline MUST always be visible**.
  - The panel and serial areas MUST NOT overlap.
  - Help text MUST render into the serial area (not “behind” it).
  - All output in TUI mode MUST be routed through the TUI renderer (no direct stdout/stderr writes that could corrupt the screen).
  - By default, the panel frame SHOULD use Unicode box-drawing characters (e.g., ┌─┐ │ └─┘) when rendering in a UTF-8 capable terminal.
  - `--ascii` MUST force ASCII-safe rendering for all TUI glyphs, including panel borders.

- If `--pty` is active:
  - The serial area MUST be read-only by default.
  - `--pty-input` MAY enable local input injection into the emulated serial input.

# Text mode panel behavior contract

- Text mode panel output MUST be line-delimited and MUST NOT share a line with serial output.
- Default behavior SHOULD be:
  - print a panel snapshot at startup (if `--panel`)
  - print a panel snapshot after each “serial burst” (as defined by a short idle gap)
- An optional “print on change” mode MAY be provided.

# Acceptance tests (manual)

These are *user-facing* checks that SHOULD pass on every release candidate:

1. `./altaid-emu ROM --panel` shows a panel snapshot, then prints ROM serial output, then prints updated snapshots at prompts.
2. `./altaid-emu ROM --ui` opens a stable TUI with statusline always visible.
3. `--term-rows/--term-cols` overrides probed sizing in TUI.
4. Ctrl-P help displays fully in TUI and text mode.
5. Ctrl-P tape commands work with an attached tape image.
6. State save/load round-trips deterministically (load -> same behavior, including tick counters if shown).
7. RAM save/load round-trips (RAM changes visible after load).
8. PTY mode toggles local input with `--pty-input` or Ctrl-P t.
