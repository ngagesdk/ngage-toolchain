# ngage-link: run your program on a real N-Gage over Bluetooth

`ngage-link` copies your build to the phone, starts it and tells you how it
ended, including panics such as `KERN-EXEC 3`. No card reader, no PC Suite.

It has two parts: `bin/ngage-link` on the PC and a small agent on the phone
(`ngagelinksrv.exe`), which `ngage-link setup` installs once.

## Requirements

* Windows 10/11 with the built-in Microsoft Bluetooth stack, or Linux with
  BlueZ (`bluetoothctl` is used for pairing).
* A Bluetooth adapter on the PC. The N-Gage needs a memory card for the
  default setup (everything goes to E:, see below).

## One-time setup

1. On the N-Gage, switch Bluetooth on and set *My phone's visibility* to
   *Shown to all* (Menu > Bluetooth, or Menu > Connectivity > Bluetooth).
2. On the PC, run:

   ```sh
   ngage-link setup
   ```

   It finds the phone, pairs with it and sends the agent to the phone.

   **Passcode:** the N-Gage pairs with a passcode (Bluetooth 1.1), so the
   phone asks for one once. On Windows, setup picks it and prints it, for
   example *"when the N-Gage asks for a passcode, enter 4821 and press OK"*:
   type that number on the phone, nothing on the PC. On Linux,
   `bluetoothctl` asks in the terminal: type any number, for example 1234,
   there and the same number on the phone. Paired once, the phone never
   asks again.
3. On the phone, accept the message, open it (Messaging > Inbox), install
   *ngage-link* and choose the memory card.

The phone shows *ngage-link ready* and setup ends with *Setup complete*. If
setup keeps waiting after the installation finished, restart the phone once:
the agent then starts by itself, as it does at every boot.

Running `ngage-link setup` again repairs a broken setup and updates the agent.

## Every day

```sh
ngage-link run build/HelloWorld.app
```

copies the files that changed to `E:\system\apps\HelloWorld\` (with the
`.rsc`, `.aif` and `.mbm` files next to an `.app`), starts the program and
waits until it exits:

```
Deploying to E:\system\apps\HelloWorld\
  copied     E:\system\apps\HelloWorld\HelloWorld.app  (41 KB, 1.2 s, 34 KB/s)
  unchanged  E:\system\apps\HelloWorld\helloworld.rsc
Started E:\system\apps\HelloWorld\HelloWorld.app (1.6 s).
Waiting for it to exit (Ctrl+C stops waiting, the program keeps running).
HelloWorld.app panicked: KERN-EXEC 3
```

The exit code is 0 for a clean exit, 3 for a panic and 1 otherwise.

Every CMake project gets two targets per `.exe` and `.app`:

```sh
cmake --build build --target HelloWorld-run      # build, copy, start, wait
cmake --build build --target HelloWorld-deploy   # build and copy only
```

`-DNGAGE_LINK_TARGETS=OFF` turns them off.

The examples also carry IDE launch entries. In Visual Studio, pick
"HelloWorld.app on N-Gage (Bluetooth)" in the Startup Item list and press F5.
It runs `ngage-link run --build`, which builds first and then runs the program
on the phone. Visual Studio only launches programs inside the opened folder, so
configuring a project that has a `launch.vs.json` copies `ngage-link.exe` next
to it (git ignores the copy). In VS Code, use Run > Start Debugging or the
"N-Gage: run" test task. `--build` works from the command line too.

The examples also have "Run ... on emulator" entries and, for `.exe` programs,
"Debug ... on emulator (whole phone)" entries. Setup builds `bin/ngage-emu`
and the recognizer; install the emulator's firmware once with `ngage-emu
install` first. The emulator stages the application and recognizer on a
temporary card and starts it without Bluetooth. `.app` resources next to the
application are staged too. Celeste's build also prepares its data files on
the temporary card. In Visual Studio, configure and build the project before
selecting an emulator entry; configuration copies `ngage-emu.exe` into the
project folder. VS Code builds through its pre-launch task; use Run Without
Debugging for its "Run ... on emulator" entry.

The debug entry boots the emulator, stops the debug-built `.exe` at startup,
and reports its code and data relocation to GDB. Rebuild the application after
updating the SDK so it includes the current debug stub. Source breakpoints are
matched in the application's address space. The debugger still controls the
**whole phone**: stepping and pausing can stop in other code, and thread-aware
debugging is not yet supported. `.app` debugging is not supported. Running or
deploying through `ngage-link --emulator` does not work.

## Debugging on the phone

Debug builds (the `ngage-debug` preset, or `CMAKE_BUILD_TYPE=Debug`) of
`.exe` programs can be debugged on the phone with breakpoints, stepping,
variables and the call stack, from Visual Studio, VS Code or gdb.

This needs an ARM gdb. `ngage-setup` downloads one into `libexec/gdb` (the
xPack GNU Arm toolchain's gdb) unless the PC already has `arm-none-eabi-gdb`
or `gdb-multiarch`; an installed
[Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads)
is found too. `ngage-gdb --version` checks it: `ngage-gdb` starts whichever gdb
it finds.

* **Visual Studio:** pick *"Debug minimal.exe on N-Gage (Bluetooth)"* in the
  Startup Item list, set a breakpoint and press F5.
* **VS Code:** Run > Start Debugging with *"Debug minimal.exe on N-Gage
  (Bluetooth)"* (needs the C/C++ extension).
* **Command line:**

  ```sh
  ngage-link debug out/build/ngage-debug/minimal.exe
  ngage-gdb out/build/ngage-debug/minimal.exe.elf -ex "target remote :2345"
  ```

`ngage-link debug` copies the program, starts it stopped at the beginning and
waits for gdb on port 2345 (`--port` changes it). The program stops at
breakpoints and at crashes, such as a `KERN-EXEC 3`, where the crash happened,
so you see the line and the variables. Pause (Ctrl+C in gdb) works too.

Limits for now: only `.exe` programs (not `.app`), only the main thread, and a
program that stops in a crash cannot continue past it. Release builds have no
debug stub and run as before.

Other commands: `ngage-link deploy`, `install <file.sis>` (opens the
installer on the phone), `info`, `ls`, `put`, `get`, `rm`, `start`, `kill`,
`stop-agent`, `devices`. `ngage-link help` lists them with their options.

## Where files go

Everything goes to the memory card (E:) by default, and the agent installs
there too. A full C: drive can make the N-Gage hang on a white screen, so
`--drive C` is only used when you ask for it, and even then the agent keeps
512 KB free on C:. Without a memory card ngage-link falls back to C: with
a warning.

## Troubleshooting

| message | fix |
|---|---|
| `N-Gage not reachable` | Bluetooth on? Phone within 10 m? |
| `the ngage-link agent is not running on the phone` | restart the phone; if that does not help, run `ngage-link setup` |
| `the phone refused the connection: pair it first` | run `ngage-link setup` (it pairs again) |
| `drive not ready: is the memory card inserted?` | insert the card or use `--drive C` |
| `not enough space on E:` | free space on the card |
| `... has no debug stub: build it as Debug` | debug a Debug build (`ngage-debug` preset) |
| `ngage-gdb: no ARM gdb found` | run `ngage-setup --ngage-link-only` (it downloads one) |

`ngage-link -v ...` prints every protocol frame.

To remove the agent, run `ngage-link stop-agent`, then uninstall *ngage-link*
in the phone's application manager. Taking the memory card out also stops it
from starting.

## Security

The agent can write any file and start any program, so it accepts only
authenticated and encrypted Bluetooth links, which means computers paired
with the phone. Pairing is the only approval; there is no prompt per
connection.

## How it works

See [tools/ngage-link/PROTOCOL.md](../tools/ngage-link/PROTOCOL.md). The agent
sources are in `device/ngagelink/` and are built by `ngage-setup` into
`lib/ngagelink/ngagelink.sis`. Tests run against a fake agent over TCP
(`tests/fake_ngage_agent.py`, `ngage-link --transport tcp:HOST:PORT`).
