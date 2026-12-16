# ngage-link wire protocol (version 1, agent 3)

`ngage-link` (this directory) and the phone agent `ngagelinksrv.exe`
(`device/ngagelink/`) talk over one Bluetooth RFCOMM connection. The tests
use the same protocol over TCP (`tests/fake_ngage_agent.py`).

## Finding the agent

The agent publishes an SDP record with two service classes: the ngage-link
UUID `7d4e47a1-5c2b-4c1e-9a6f-0e4e4c000001` and Serial Port (`0x1101`). Its
protocol descriptor list names the RFCOMM channel, which the phone's stack
picks. The channel accepts only authenticated and encrypted links, so only
paired computers can connect; there is no prompt per connection.

Linux looks the channel up with a built-in SDP client (L2CAP PSM 1).
Windows connects by service UUID and lets the Bluetooth stack do the lookup.

## Frames

All numbers are little endian.

| field   | size | meaning                                             |
|---------|------|-----------------------------------------------------|
| sync    | 2    | `N` `L` (0x4E 0x4C)                                 |
| channel | 1    | 0 control, 1 files, 2 process                       |
| type    | 1    | message type; bit 7 set in replies and events       |
| seq     | 2    | request number, echoed in the reply; 0 for events   |
| length  | 4    | payload bytes, at most 65536                        |
| payload | n    |                                                     |

Strings are UTF-16LE with a 16-bit length in characters (Symbian
descriptors). Every reply payload starts with a 32-bit Symbian error code
(0 = success); the fields listed below follow only on success. Requests are
answered in order; the host may keep several in flight (it sends up to four
`PUT_DATA` frames ahead).

## Messages

| channel | type | request payload                       | reply data                                  |
|---------|------|---------------------------------------|---------------------------------------------|
| control | 0x01 HELLO    | u16 host protocol version    | u16 protocol, u16 agent version, u8 n, n × (u8 drive letter, u32 free KB, u32 size KB), str agent path, str service name |
| control | 0x02 PING     | –                            | –                                           |
| control | 0x03 SHUTDOWN | –                            | – (the agent exits after replying)          |
| files   | 0x01 STAT     | str path                     | u32 size, u32 CRC-32, u32 attributes        |
| files   | 0x02 PUT_BEGIN| str path, u32 size, u32 CRC-32 | – (checks free space, creates folders)    |
| files   | 0x03 PUT_DATA | bytes                        | –                                           |
| files   | 0x04 PUT_END  | –                            | – (CRC checked, then the file replaces the old one) |
| files   | 0x05 DELETE   | str path                     | –                                           |
| files   | 0x06 MKDIR    | str path                     | –                                           |
| files   | 0x07 LIST     | str directory                | u32 n, n × (u8 is-dir, u32 size, str name)  |
| files   | 0x08 GET      | str path, u32 offset, u32 length | u32 file size, bytes                    |
| process | 0x01 START    | str path, str arguments      | u32 process id (.app files go through apparc) |
| process | 0x02 KILL     | –                            | – (kills the program started last)          |
| process | 0x03 INSTALL  | str path of a .sis           | – (opens the installer)                     |
| process | 0x04 START_DEBUG | str path, str arguments   | u32 process id (`.exe` only; the program's debug stub stops it at the start) |
| debug   | 0x01 INFO     | –                            | u32 code address (copy), u32 code link address, u32 code size, u32 data address, u32 data link address, u32 data size, u32 process id, u32 main thread id |
| debug   | 0x02 READ     | u32 address, u32 length      | bytes (KErrBadDescriptor if not readable)   |
| debug   | 0x03 WRITE    | u32 address, bytes           | – (code writes flush the caches)            |
| debug   | 0x04 REGS     | u32 thread id                | 17 × u32: r0..r15, cpsr                     |
| debug   | 0x05 SET_REGS | u32 thread id, 17 × u32      | – (sp cannot change)                        |
| debug   | 0x06 RESUME   | –                            | –                                           |
| debug   | 0x07 SUSPEND  | –                            | – (the stop arrives as a STOPPED event)     |

Events (seq 0):

| channel | type | payload |
|---------|------|---------|
| process | 0x81 EXITED | u32 process id, u8 exit type (0 kill, 1 terminate, 2 panic), i32 reason, str category |
| debug   | 0x81 STOPPED | u32 thread id, u32 reason (Symbian TExcType, 100 = start, 101 = interrupted), u32 pc |

CRC-32 is the zlib/IEEE one (polynomial 0xEDB88320).

## Debugging

The debug channel (3) is answered by the program, not by the agent. A Debug
build links a small stub (`lib/ngagelink/ngage_debugstub.lib`) that crt0
calls before anything else. After `START_DEBUG` the stub:

* copies the program's code into a `RChunk::CreateLocalCode` chunk and applies
  the E32 relocations again (the loaded code is read-only from user mode, the
  copy is not), then runs from the copy, so breakpoints can be written into it;
* installs an exception handler: a breakpoint (`0xE7F001F0`, Thumb `0xDE01`)
  or a crash stops the thread and sends `STOPPED`; `RESUME` returns from the
  handler with the registers as they are then;
* answers channel-3 requests from a helper thread.

The agent passes channel-3 frames through a global chunk `NGLinkDbg`
(two mailbox slots) and the semaphores `NGLinkDbgToStub` /
`NGLinkDbgToAgent`; see `device/ngagelink/src/ngagedbg.h`. Programs built
without the stub run normally and the host reports that after 20 seconds.

`ngage-link debug` turns this into the gdb remote protocol on
`localhost:2345`. `qOffsets` gives the code copy's offset (Text) and the data
offset (Data/Bss); `ngage.ld` keeps code and data in separate ELF segments
for that. gdb single-steps by planting breakpoints itself (`vCont;c` only).

## Rules the agent enforces

* Writes keep 512 KB free on C: and 16 KB elsewhere; a full C: drive can hang
  the N-Gage on a white screen.
* `PUT_BEGIN` writes to `<path>.nlk`; `PUT_END` renames it over the target,
  so an interrupted transfer never leaves a half-written program.
* A program started by `START` is killed before its files are replaced and
  before the next `START`.

The host asks `GET` for 8 KB at a time: a 32 KB reply loses the connection
and restarts the phone.
