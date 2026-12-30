# IQ stream

Two-channel IQ over TCP, from a process that owns the radio to blah2. On macOS,
where blah2 runs in a Linux container and cannot reach USB, a bridge on the
host serves the RSPduo and blah2's `Network` capture source connects to it. A
synthetic stand-in serves generated IQ the same way for tests.

| Piece | Where |
| --- | --- |
| Protocol v1: constants, encoders, decoder | `src/capture/network/IqStream.{h,cpp}` |
| The device interface a server streams | `src/capture/network/IqDevice.h` |
| The server: one client, pump, send queue, status lines | `src/capture/network/IqStreamServer.{h,cpp}` |
| Tests | `test/unit/capture/TestIqStream.cpp` |

The server listens (default `127.0.0.1:30120`), blah2 is the client and
reconnects. The connection can also be made the other way round, see
[Who connects](#who-connects). blah2 owns the tuner settings and sends them in
HELLO, so the server needs no config of its own.

## Who connects

Normally blah2 connects to the server. With `BLAH2_CAPTURE_LISTEN=true` (or
`listen: true` in `capture.device`) blah2 listens on `BLAH2_CAPTURE_HOST` and
`BLAH2_CAPTURE_PORT` instead, and the server connects to it, started with
`--connect <address:port>`. Only the TCP connection turns round: blah2 is still
the client, sends HELLO first, and the messages are the same.

Docker Desktop on Windows needs this. A connection that a container opens to
Windows goes through
[Docker Desktop's own TCP/IP stack](https://www.docker.com/blog/how-docker-desktop-networking-works-under-the-hood/)
and takes far more CPU than one that Windows opens to a container. Measured
with Docker Desktop 4.103 on a 2-core Windows machine, at 2 MHz (16 MB/s) with
blah2 processing the stream: 53% of the samples arrived when blah2 connected,
all of them when the other end did.

The server tries again every second while nobody listens, and after a stream
ends. While the device cannot be opened, or fails within 5 s of it, the wait
grows to 5 s.

## Messages, version 1

TCP, all fields little-endian. Every message is a 16-byte header, then
`payload_len` bytes of payload.

| Offset | Field | Type | Value |
| --- | --- | --- | --- |
| 0 | `magic` | `char[4]` | `RIQS` |
| 4 | `version` | `uint16` | 1 |
| 6 | `type` | `uint16` | 1 HELLO, 2 TUNE, 3 DATA, 4 ERROR |
| 8 | `payload_len` | `uint32` | Bytes after the header |
| 12 | `reserved` | `uint32` | 0 |

### HELLO, client to server, 32 bytes

The tuner settings from blah2's config, the same `capture.*` keys RspDuo reads.
The server opens the device with exactly these.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | `fs` (Hz) | `uint32` |
| 4 | `fc` (Hz) | `uint32` |
| 8 | `agcSetPoint` | `int32` |
| 12 | `bandwidthNumber` | `int32` |
| 16 | `gainReductionA` (dB) | `int32` |
| 20 | `gainReductionB` (dB) | `int32` |
| 24 | `lnaState` | `int32` |
| 28 | `dabNotch` | `uint8`, 0 or 1 |
| 29 | `rfNotch` | `uint8`, 0 or 1 |
| 30 | `reserved` | `uint16`, 0 |

### TUNE, client to server, 20 bytes

A live retune. The server applies it and reports it in DATA.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | `generation` | `uint32`, chosen by the client |
| 4 | `fc` (Hz) | `uint32` |
| 8 | `gainReductionA` (dB) | `int32` |
| 12 | `gainReductionB` (dB) | `int32` |
| 16 | `lnaState` | `int32` |

### DATA, server to client, 48 + 8 × `n_samples` bytes

| Offset | Field | Type | Meaning |
| --- | --- | --- | --- |
| 0 | `seq` | `uint64` | Index of this frame's first sample per channel since the stream started |
| 8 | `fs` (Hz) | `uint32` | Rate the device is actually running |
| 12 | `fc` (Hz) | `uint32` | Frequency of `tune_generation`, or the one a failed TUNE left the device on |
| 16 | `channels` | `uint16` | 2 |
| 18 | `format` | `uint16` | 1: int16 |
| 20 | `n_samples` | `uint32` | Samples per channel, at most 262144 |
| 24 | `flags` | `uint32` | bit 0 overload A, bit 1 overload B |
| 28 | `overload_count_a` | `uint32` | Overload onsets on tuner A since the device opened |
| 32 | `overload_count_b` | `uint32` | Same, tuner B |
| 36 | `peak_dbfs_a` | `int32` | Highest peak level on A over the last second, centi-dBFS |
| 40 | `peak_dbfs_b` | `int32` | Same, B |
| 44 | `tune_generation` | `uint32` | Last TUNE applied, 0 before any |
| 48 | samples | `int16[4 × n_samples]` | `I_A, Q_A, I_B, Q_B` per sample: the RspDuo `.iq` save-file layout |

A is the reference channel, B the surveillance channel.

### ERROR, server to client, 4 to 1028 bytes

The server closes the connection after it.

| Offset | Field | Type |
| --- | --- | --- |
| 0 | `code` | `uint32` |
| 4 | `detail` | UTF-8, the rest of the payload, at most 1024 bytes |

| Code | Name | Sent when |
| --- | --- | --- |
| 1 | `busy` | Another client is connected |
| 2 | `api-missing` | The radio's driver or API is not installed |
| 3 | `api-error` | The API is installed but failing |
| 4 | `no-device` | No radio found |
| 5 | `bad-settings` | The device cannot run the HELLO's settings |
| 6 | `device-error` | Opening or streaming failed |

## Rules every v1 decoder enforces

A stream that breaks one is a protocol error: drop the connection.

| Check | Rule |
| --- | --- |
| Header | `magic` is `RIQS`, `version` is 1, `type` is 1 to 4, `reserved` is 0 |
| HELLO | `payload_len` is exactly 32; its `reserved` is 0 |
| TUNE | `payload_len` is exactly 20 |
| DATA | `payload_len` is 48 to 48 + 8 × 262144 and equals 48 + 8 × `n_samples`; `n_samples` ≤ 262144; `channels` 2; `format` 1 |
| ERROR | `payload_len` is 4 to 1028 |

The header is checked before any payload is waited for, so a hostile length
costs nothing. A frame is at most 2 MiB plus 64 bytes.

## Semantics

| Field | Rule |
| --- | --- |
| `seq` | Counts every sample the device produced since HELLO, including lost ones: those the device lost itself (see [Lost samples](#lost-samples)) and those dropped from the send queue. Frame `k+1` starts at `seq_k + n_samples_k` unless samples were lost; the jump is exactly the number lost. A loss in the device shows at the next frame cut once it is known. |
| `tune_generation`, `fc` | Always a matching pair: frames before a TUNE is applied carry the old generation and old `fc`, frames after carry the TUNE's `generation` and the `fc` the device then reports. 0 and the HELLO's `fc` (as the device set it) until the first TUNE. A TUNE that fails after it changed the frequency leaves the device there: frames after it carry that `fc` with the old generation. |
| `peak_dbfs_a/b` | The highest peak the device reported over the last second of the stream (less right after HELLO). The server reads the device's peak about every 5 ms, so a frame carries the 1 s peak blah2 reads from a local RSPduo once a second. `round(dBFS × 100)`, 0 = full scale. No peak, or below -200 dBFS, is sent as -20000; the value is clamped to at most +20000. |
| samples | Lossless for a device delivering int16 (the RSPduo). Other values are rounded half away from zero and clipped to int16, NaN as -32768, as in the IQ cache. |

## Server rules

- At startup the state comes from the device's readiness check: `waiting`, or
  `api-missing` / `api-error` / `no-device` with a detail. The process keeps
  running and retries on the next HELLO.
- One client at a time. A second client gets ERROR `busy` and is closed; the
  first keeps streaming.
- The client sends HELLO within 5 s of the connection, else it is closed. HELLO
  runs the readiness check and opens the device with exactly its settings. On
  failure: ERROR with the code and detail, close, and the state becomes that
  code's name (`bad-settings`: state `waiting`, detail `bad-settings: ...`).
  On success: state `streaming`, and DATA follows.
- Frames are cut from what the device delivered at least every 10 ms, at
  most 262144 samples each. The device is never slowed by a slow client: frames
  wait in a send queue of about 1 s of samples, and when it is full new frames
  are dropped and `seq` jumps by the samples dropped. Each jump of `seq` counts
  as one gap, whatever caused it.
- TUNE retunes the device while frames keep flowing. If the device accepts it,
  later frames carry its generation and the new `fc`; if not, nothing changes
  and the client's wait for the generation times out. If the device fails after
  the frequency was set, the frames carry the new `fc` with the old generation.
  The client then drops the connection, and its next HELLO opens the device with
  the last tuning that was applied. A TUNE that arrives while
  the device is still starting is applied as soon as it is ready, unless that
  takes over 10 s. When several wait, only the newest is applied.
- An RSPduo gets the frequency first, then the gains. With AGC off, only a tuner
  whose gain or LNA state changes is updated, and both at once when they get the
  same. Tuner B is also updated after a frequency change if its gain differs from
  A's, because the driver can leave it on A's. On a Mac each gain update takes
  1.3 to 2.7 s. A frequency takes about 10 ms, but some changes (101.6 to
  204.64 MHz) take as long as a gain. With AGC on, both tuners are updated every
  time, in under 0.1 s.
- Until all of a TUNE is set the frames still carry the old generation and `fc`,
  although the device may be on the new frequency already.
- TUNE before HELLO, a second HELLO, DATA or ERROR from the client, a protocol
  error, EOF or a socket error ends the session.
- Ending a session, for any reason: stop the device, close the client, state
  `waiting` (or `device-error` if streaming failed, after an ERROR to the
  client), and accept the next client.
- A dead client never raises SIGPIPE.

## Client rules (blah2's Network source)

- Validate `magic`, `version`, `type`, `payload_len`, `channels` and `format`
  as above.
- DATA `fs` must equal blah2's configured `fs`, and DATA `fc` its current
  `fc`. Otherwise log the mismatch once, drop the connection and reconnect.
- A `seq` gap is counted and logged (rate-limited); samples keep flowing.
- On disconnect or connect failure, retry every 1 s rising to 5 s. Log the
  first failure, then at most once a minute. Never exit.
- `retune()`: send TUNE, return true only when a DATA frame shows that
  generation applied within 8 s, enough for a slow frequency change and a gain
  update for each tuner. A TUNE applied later is still taken up.
- `get_overload*` and `get_peak_dbfs`: the values of the last DATA frame.
- With `saveIq` on, write each frame's raw int16 samples to the save file, the
  RspDuo format, so replay works.

## Lost samples

SDRplay's driver numbers every sample, and the bridge compares those numbers
with the samples it was handed. What is missing makes `seq` jump and adds to
`lost` in the status line.

- An RSPduo at 2 MHz loses nothing while the computer has CPU time to spare. On
  a Mac with every core busy (load 20 to 29 on 15 cores), 5 to 60% of the
  samples went missing.
- SDRplay's service reads the radio. macOS runs it at priority 20 and ordinary
  programs at 31, so it is the first to be starved: its USB transfers time out
  ("transfer error: timed out" in `/Library/Logs/sdrplayservice_err.log`).
  Leaving a few cores free, for example with Docker Desktop's CPU limit, is what
  helps. The bridge cannot raise the service's priority without root.
- The driver hands samples over through a buffer of about half a second. When
  the bridge itself is starved for longer, the driver's numbers leap ahead by a
  whole buffer, and often fall back within 150 ms. So a leap of half a second or
  more counts as a loss only when a second of samples has followed it. Until
  then `seq` and `lost` do not show it.
- After such a stall the driver may go on up to half a second late, and give
  some samples twice or out of order, until the device is opened again.

In four 24 s streams with 10 s of such a load, the samples delivered and lost
together came to within 1% of what the clock says the radio produced.

## Status lines

The bridge and the stand-in print one JSON object per line on stdout, at
every change of state, detail, client, `fs` or `fc`, and every 5 s while
streaming. Logs go to stderr.

```json
{"state":"streaming","detail":"","source":"rspduo","fs":2000000,"fc":204640000,"client":true,"samples":120000000,"gaps":0,"lost":0}
```

| Key | Meaning |
| --- | --- |
| `state` | `waiting`, `streaming`, `api-missing`, `api-error`, `no-device`, `device-error`, `stopped` |
| `detail` | Why, for a failure state, or for `waiting` with `--connect` once nobody has answered for 30 s; empty otherwise |
| `source` | `rspduo` or `synthetic` |
| `fs`, `fc` | The device's values while it is open, else 0 |
| `client` | A client is connected; for a server that connects, one that has sent its HELLO |
| `samples` | Samples per channel sent since the process started |
| `gaps` | Losses since the process started: jumps of `seq` and capture-buffer overruns (logged; `seq` cannot show them) |
| `lost` | Samples per channel lost since the process started, in the device and from the send queue: the sum of the `seq` jumps |

Keys may be added; a reader ignores those it does not know.

SIGTERM or SIGINT stops the device, closes the client, prints state `stopped`,
and the process exits 0 within 2 s. If the RSPduo is starting or being retuned,
the driver first has to finish the update it is on, which adds up to 3 s on a
busy Mac. On Windows the console control events do
the same: Ctrl+C, Ctrl+Break, console close, logoff and shutdown (for the last
three the process waits up to 4 s for the device to be released, as Windows
then ends it).

`--stop-on-stdin-eof` (every OS, off by default) stops the same way when stdin
reaches end of file or fails to read. It is for a parent without a console:
it keeps the child's stdin pipe open and closes it to stop the child, which
also stops when the parent dies. stdin must be a pipe the parent holds open:
with `/dev/null` (`NUL`) or no stdin at all, the process stops at once.

## Versioning

A v1 decoder rejects every other version. Any change to a layout or a rule
above bumps `version`; there are no optional fields.
