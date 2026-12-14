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

   It finds the phone, starts pairing (enter the same passcode, for example
   1234, on the PC and on the phone), then sends the agent to the phone.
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

In Visual Studio pick the target in the build menu. `-DNGAGE_LINK_TARGETS=OFF`
turns them off.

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
