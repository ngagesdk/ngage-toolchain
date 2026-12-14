# ngage-link wire protocol (version 1)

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

Events (seq 0):

| channel | type | payload |
|---------|------|---------|
| process | 0x81 EXITED | u32 process id, u8 exit type (0 kill, 1 terminate, 2 panic), i32 reason, str category |

CRC-32 is the zlib/IEEE one (polynomial 0xEDB88320).

## Rules the agent enforces

* Writes keep 512 KB free on C: and 16 KB elsewhere; a full C: drive can hang
  the N-Gage on a white screen.
* `PUT_BEGIN` writes to `<path>.nlk`; `PUT_END` renames it over the target,
  so an interrupted transfer never leaves a half-written program.
* A program started by `START` is killed before its files are replaced and
  before the next `START`.
