# IQ cache

blah2 keeps the raw IQ of its most recent CPIs in a shared-memory file, so that
other processes on the node can read a CPI after the fact. For example,
retina-tracker can save the CPIs around an anomaly to the SD card, or
retina-telemetry can send them to the server. Configured by `process.iqCache`
(see `config/README.md`), off by default.

| Piece | Where |
| --- | --- |
| The layout, the contract between writer and readers | `src/data/IqShmLayout.h` (version 1) |
| The writer | `IqCache` (`src/data/IqCache.{h,cpp}`), called by the front stage in `src/blah2.cpp` |
| The tuning log | `TuningLog` (`src/data/TuningLog.{h,cpp}`), mirrored into the file |
| The reader | `python/blah2_iq.py`, one file, needs only numpy. Consumers copy it. |
| Tests | `test/unit/data/TestIqCache.cpp`, `test/unit/data/TestTuningLog.cpp`, and the cross-process `test/shm/run.sh` |

Status: writer and reader built, tested, measured and soaked for 6 h on a node
(below), and replay reproduces the live output exactly. Not yet
wired into any consumer, and the retina-node changes they need are not made.

## Why shared memory

The nodes are short of both RAM and compute, and more than one reader is
planned. With shared memory a reader maps the file and reads frames in place:
no copy in blah2, no socket, no server threads, and no lock the radar could wait
on. However many readers there are, they cost the radar nothing. An HTTP read
path was designed first and dropped for this reason.

`/dev/shm` is a `tmpfs`: its files are RAM, never written to the SD card. These
nodes have no swap, so it stays in RAM. The file survives a blah2 crash or
restart (useful for looking at the last seconds before a crash) and is lost on
reboot.

## What is stored, and what deliberately is not

The rule: store per CPI only what exists nowhere else.

- **retina-telemetry already sends per CPI** (`DetectionFrame`): detections,
  ADS-B tags, tracks, `seq`, `boot_id` and `config_version`, all under `t`,
  which is this cache's `timestamp` divided by 1000. None of it is repeated
  here.
- **Reproducible from the samples:** the map, the detections, the peak sample,
  and whether the clutter filter failed. The processing chain is deterministic
  (see [Replay](#replay-reproduces-the-live-output)).
- **Changes rarely:** `fc`, gain and LNA state. These go in the tuning log, one
  entry per change rather than one per CPI.

That leaves a timestamp, an id and the samples per CPI, plus a few facts per
run.

## The file, layout version 1

All little-endian. Every region starts on a 4096-byte page.

| Region | Offset | Size | Holds |
| --- | --- | --- | --- |
| Header | 0 | 256 B (page 0) | Run facts and the live counters, below |
| Slot table | `slotTableOffset` | 16 B per slot | `{cpiId, timestamp}` per slot |
| Config | `configOffset` | 64 KiB | `config.yml` as blah2 loaded it (`configBytes` long) |
| Tuning log | `tuningOffset` | 64 B × 4096 | Tuning entries, below |
| Slots | `slotsOffset` | `slotStride` per slot | Samples |

### Header

| Offset | Field | Type | Meaning |
| --- | --- | --- | --- |
| 0 | `magic` | `char[8]` | `BLAH2IQ\0` |
| 8 | `layoutVersion` | `uint32` | 1 |
| 12 | `fs` | `uint32` | Sample rate (Hz) |
| 16 | `runId` | `uint64` | blah2's start time (POSIX ms). 0 while the file is being initialised. |
| 24 | `cpi` | `double` | Configured CPI (s) |
| 32 | `nSamples` | `uint32` | Samples per channel per CPI |
| 36 | `nSlots` | `uint32` | CPIs held |
| 40 | `tuningCapacity` | `uint32` | 4096 |
| 44 | `tuningEntryBytes` | `uint32` | 64 |
| 48-96 | `slotStride`, `slotTableOffset`, `configOffset`, `configBytes`, `tuningOffset`, `slotsOffset`, `totalBytes` | `uint64` | Geometry |
| 104 | `nWritten` | `uint64` | Frames published this run. Frame `n` is complete once `nWritten > n`. |
| 112 | `nTuning` | `uint64` | Tuning entries published this run |
| 120 | `nInexact` | `uint64` | Frames that needed rounding or clipping. Always 0 on an RSPduo. |
| 128 | `imageTag` | `char[128]` | blah2's image, from the `BLAH2_IMAGE` environment variable. Empty if unset. |

### Per CPI: slot table entry and samples

| Field | Type | Meaning |
| --- | --- | --- |
| `cpiId` | `uint64` | CPIs written before this one in the run. `UINT64_MAX` in a slot not yet written this run, so a fresh slot never looks like frame 0. |
| `timestamp` | `uint64`, POSIX ms | `time[0] / 1000`, the value this CPI's `/api/map`, `/api/detection`, `/api/timing` and telemetry frame carry. The lookup key. |
| samples | `int16[4 * nSamples]` | Interleaved `I_ref, Q_ref, I_surv, Q_surv`, the `.iq` recorder's layout. 8,000,000 B at the fleet config, in a 8,003,584 B page-aligned slot. |

Frame `cpiId` lives in slot `cpiId % nSlots`.

The samples are the ones the front stage pulled out of the capture buffers for
this CPI, before the clutter filter: exactly the input the live processing chain
ran on, with no scaling. The timestamp is taken when the front stage pulls the
CPI. The samples are the oldest in the capture buffer at that moment, so their
window spans `cpi` seconds and ends at or up to half a CPI before `timestamp`.

int16 is lossless for the RSPduo, whose samples arrive as int16 and are
converted to double exactly (`src/capture/rspduo/RspDuo.cpp`). Other devices may
deliver values int16 cannot hold. Those are rounded half away from zero and
clipped (NaN is stored as -32768), counted in `nInexact`, and one warning is
logged per run. A value is never changed silently.

### Per change: tuning entry

The fleet runs with AGC off (`bandwidthNumber: 0`), so gain and LNA state
change only at startup and on a live retune (in practice Auto-Calibrate, which
can leave the radio on retuned values for days without writing `config.yml`).
Neither the config file nor retina-telemetry's `NodeConfig` (which has no gain
fields) can therefore be trusted for a given CPI. The log can.

| Offset | Field | Type | Kinds |
| --- | --- | --- | --- |
| 0 | `timestamp` | `uint64`, POSIX ms, the frames' clock | all |
| 8 | `kind` | `uint8`: 0 Config, 1 Retune, 2 GainEvent | all |
| 9 | `tuner` | `uint8`: 1 A (reference), 2 B (surveillance) | GainEvent |
| 12 | `fc` | `uint32`, Hz | Config, Retune |
| 16 | `generation` | `int64` | Retune |
| 24 | `gainReductionA` | `int32`, dB | Config, Retune |
| 28 | `gainReductionB` | `int32`, dB | Config, Retune |
| 32 | `lnaState` | `int32`, shared by both tuners | Config, Retune |
| 36 | `gRdB` | `uint32`, dB | GainEvent |
| 40 | `lnaGRdB` | `uint32`, dB | GainEvent |
| 48 | `systemGainDb` | `double`, dB | GainEvent |

| Kind | Written by | When |
| --- | --- | --- |
| `Config` | `blah2.cpp`, once | At startup, before capture opens the SDR, from `config.yml` |
| `Retune` | `Capture.cpp` retune thread | When blah2 applies a live retune, alongside its ack |
| `GainEvent` | `RspDuo::event_callback` | When the SDRplay API reports `sdrplay_api_GainChange` for one tuner |

Entry 0 is always the `Config` entry and is never overwritten. Entry `i >= 1`
sits at position `1 + (i - 1) % 4095`. The in-process `TuningLog` keeps the
same entries; `TuningLog::attach()`, which must come after `set_config()`,
replays them into the file and then mirrors each new one.

`GainEvent` entries are appended from the SDRplay event callback. The
callback must never wait on a lock held by a thread inside an SDRplay API call
(see `RspDuo::event_callback`), so `TuningLog`'s mutex, and the file write it
covers, is only ever held for the append itself.

`GainEvent` is what makes amplitude comparable. `lnaState` is an index from 1
to 9 whose dB depends on the frequency band, while the event reports the gain
reductions in dB and `systemGainDb`, the API's overall system gain. It also
covers any gain change, including AGC if a node ever enables it. On owl-ded9
it fires at startup, twice per tuner, so the log opens with duplicate entries.

It also fires on a live retune. On owl-ded9 (2026-11-24) three retunes through
`/capture/retune` (gain 22/22; `fc` 214 MHz; back to 213 MHz at 20/20) each
logged a `Retune` entry with the right generation and values. The 8
`GainEvent`s matched blah2's own `Gain change` log lines one for one,
including intermediate states while the tuners moved. Two things for readers:

- **`systemGainDb` moves with `fc`.** At the same 20 dB reduction it was
  0.31 dB lower at 214 MHz than at 213 MHz, which the requested gains alone
  do not show.
- **A `GainEvent` can precede its `Retune` entry.** The callback fires while
  the retune call is still running, and the `Retune` entry is written when the
  call returns. Match them by time, not by order.
- **No frame mixes the two tunings.** The tuners change while the retune
  call is still running, so blah2 drops the samples that arrive during the
  call, and when it returns it also drops those already in its capture
  buffers. The first frame after a retune holds only samples taken after it.
  The samples on either side of a retune are not contiguous: the gap is the
  length of the retune call plus whatever the buffers held (up to one CPI),
  and the first frame after it is pulled one CPI later still. On owl-ded9 a
  gain retune put 1.4-1.7 s between frame timestamps, against 0.5 s
  normally. A failed retune leaves the same gap. Only retunes that change gain
  have been measured this way; a retune that changes `fc` takes the same path.

**A frame's tuning** is the last `Config` or `Retune` entry at or before the
frame's `timestamp` minus one `cpi`, for `fc` and the requested gains, and the
last `GainEvent` for each tuner before the same point, for the measured gains.
The rule is exact for retunes. blah2 clears its buffers and takes the `Retune`
entry's timestamp under the same locks, so the first frame built after a
retune is pulled at least one CPI after that timestamp, and every frame before
it was pulled before it. A retune's `GainEvent`s fall in the gap between two
frames. Only a gain change with no retune around it (AGC, which the fleet
leaves off) can land inside a frame's sample window.

## Reading without locks

blah2 never waits for a reader and readers never lock anything. The writer
publishes a frame by storing `nWritten` with release order after the samples and
slot entry are written. Correctness rests on one check, done **after** the
reader has finished using a frame:

> Frame `cpiId` is intact if `nWritten < cpiId + nSlots - 1`, and `runId` is
> unchanged.

The writer only ever overwrites the slot holding frame `nWritten - nSlots`, so
this keeps a whole slot, one CPI, between a reader and the writer. Any memory
reordering lasts microseconds, so the margin is generous, and it does not need
memory barriers Python cannot issue. The cost is that the two oldest frames in
the ring are never readable: a reader has about `nSlots - 2` CPIs, 23 s at
`nCpi: 48`, to use a frame after it is written.

`python/blah2_iq.py` implements this, and so does `IqCache::index()` and
`IqCache::read()` in C++, as the reference:

```python
from blah2_iq import IqCache, to_complex

cache = IqCache()                          # /dev/shm/blah2-iq, read-only
cache.refresh()                            # remap after a blah2 restart or resize
for frame in cache.index():                # readable now, oldest first
    samples = cache.read(frame.timestamp)  # int16 (nSamples, 4), or None if lapped
    with open(f"{frame.timestamp}.iq", "wb") as f:
        if cache.save(frame.timestamp, f) is None:
            ...                            # lapped mid-write: discard the file
tuning = cache.tuning()                    # entry 0 is the config tuning
```

`save()` writes straight from shared memory to the file with no copy in the
reader, then checks. Every use must be checked: a reader that keeps a view and
uses it later has no protection.

## The file's lifecycle

- **Startup, cache on:** blah2 opens the file. If it exists at the right size it
  is reused, so a restarted blah2 never doubles the memory a still-mapped reader
  holds. Any other size is deleted and recreated: shrinking a file in place
  would kill a reader that has it mapped with SIGBUS. Every page is then
  reserved with `posix_fallocate`, so a node short of RAM fails at startup with
  an error, before the SDR is opened, rather than with SIGBUS mid-run. The
  header is written with `runId = 0` and `runId` is published last.
- **Startup, cache off:** blah2 deletes the file. tmpfs would otherwise keep it,
  and its RAM, until reboot.
- **Readers** call `refresh()`, which remaps when the file's inode or `runId`
  changes. Frames from an earlier run are never returned. After a resize a
  reader's old mapping keeps the old file's memory alive until it refreshes, so
  the RAM is briefly doubled. Resizes only happen on a config change.
- **blah2 exits:** the file stays.

## Where the cache taps in, and why there

`src/blah2.cpp`, in the front stage, right after `extract_buffer` and the
retune latch, before the clutter filter. Later is too late: the clutter filter
overwrites the surveillance channel `y`, and ambiguity drains the reference
channel `x`. The write shows up as its own `iq_cache` stage in `/api/timing`
and counts towards `cpi`. The key is present only when the cache is enabled.

## Size and RAM

At the fleet config (`fs` 2 MHz, `cpi` 0.5 s), one CPI is 1,000,000 samples per
channel, 8 MB per slot. The file is reserved whole at startup and never grows.
It shows in `/proc/meminfo` under `Shmem` and reduces MemAvailable by its size,
as the earlier heap version did.

| `nCpi` | File | Readable history at 2 CPI/s |
| --- | --- | --- |
| 24 | 192 MB | 11 s |
| 48 | 384 MB (366 MiB) | 23 s |
| 60 | 480 MB | 29 s |

`/dev/shm` is capped at half of RAM, 1006 MB on a 2 GB node, which puts the
ceiling near 120 CPIs; the RAM budget is the real limit well before that.

Measured on 2026-11-17 on three 2 GB Pi 5 nodes (owl-ded9, jonathan-node-1,
jonathan-node-2) running v0.8.0 at ±1000 Hz with no swap: MemAvailable was
715-800 MB, which leaves a working budget of about 500 MB with about 250 MB
spare. `docker stats` reads 0B on these nodes because the kernel boots with
`cgroup_disable=memory`; use per-process RSS and `/proc/meminfo`.

## Measured cost

owl-ded9, 2026-11-22, commit `8426e14`, `nCpi: 48`, `fs` 2 MHz, `cpi` 0.5 s,
±1000 Hz. 292 s windows. Readers ran in the retina-tracker image with
`/dev/shm` mounted read-only.

| | v0.8.0 | off | on | on + burst reader | on + scan reader | off |
| --- | --- | --- | --- | --- | --- | --- |
| Throughput (CPI/s) | 1.9989 | 1.9995 | 2.0011 | 1.9985 | 2.0024 | 2.0023 |
| Shmem | 91 MB | 91 MB | 458 MB | 458 MB | 458 MB | 92 MB |
| MemAvailable, mean / min | 887 / 872 MB | 895 / 878 MB | 526 / 502 MB | 510 / 490 MB | 504 / 484 MB | 898 / 883 MB |
| `iq_cache` stage | | | 13.8 ms | 13.1 ms | 13.0 ms | |
| Front stage (extract, cache, clutter) | 199.2 ms | 197.2 ms | 218.4 ms | 216.7 ms | 218.5 ms | 198.7 ms |
| Back stage | 260.1 ms | 253.9 ms | 255.9 ms | 257.2 ms | 249.7 ms | 253.8 ms |
| blah2 CPU (% of one core) | 107.0% | 107.6% | 110.8% | 110.8% | 111.0% | 107.6% |
| Reader CPU | | | | 0.0% | 1.1% | |

- Real time held throughout. The write costs 13-14 ms and about 3 points of
  one core, the same as the earlier heap-backed version (2026-11-20).
  `extract_buffer` rises about 6 ms with the cache on, from memory contention.
- The scan reader copied every CPI (826 frames, none lapped), 5.3 ms per frame.
  blah2's CPU and stage times did not change: readers cost the radar nothing
  measurable. The burst reader saved 20 frames every 30 s to `/dev/null`, which
  the kernel does not read, so it measured bookkeeping only.
- blah2's RSS (557 MB with the cache on) counts the shared pages it maps; the
  RAM is counted once, as Shmem.

**Scaling with more readers.** blah2 does no work per reader and the file does
not grow, so extra readers cost only their own CPU and RAM and the memory
bandwidth of the bytes they touch: 32 MB/s for a reader copying every CPI, or
160 MB per 20-CPI burst. Three readers at once were not measurable (below). The
first sign of saturation would be `extract_buffer` and `clutter_filter` rising.
Readers should prefer `save()` to `read()` when writing to disk, and touch only
the samples they need. Each reader process costs about 25-30 MB of RAM of its
own (a Python interpreter and numpy).

**Saving to the SD card.** A reader saving oldest first has, for the frame at
position k from the oldest, k + 1 CPIs of time before blah2 overwrites it. So
every readable frame can be saved whenever the card writes faster than the
radar produces data, 16 MB/s at the fleet config. Below that rate a save loses
its oldest frames. The deadline is per reader and does not change with their
number.

### Saving to the SD card, owl-ded9, 2026-11-24

`blah2:iqcache-replay` (the branch plus `blah2_replay`), `nCpi: 48`, the same
config as above. 5-minute windows. Savers wrote each frame to its own file on
`/data` (the SD card's ext4 partition) with an `fsync`, then deleted the files
after each burst.

| | no readers | 1 saver, 20 frames / 60 s | scanner + 2 savers, 20 frames / 60 s each, staggered | 1 saver, whole ring / 90 s |
| --- | --- | --- | --- | --- |
| Throughput (CPI/s) | 2.001 | 1.998 | 2.001 | 2.002 |
| blah2 CPU (% of one core) | 110.2% | 110.1% | 110.2% | 110.1% |
| `iq_cache` stage | 13.9 ms | 14.1 ms | 15.4 ms | 13.7 ms |
| `clutter_filter` | 165.5 ms | 165.4 ms | 168.9 ms | 166.1 ms |
| `ambiguity_processing` | 173.3 ms | 171.9 ms | 175.2 ms | 174.9 ms |
| MemAvailable, mean / min | 475 / 458 MB | 455 / 432 MB | 391 / 367 MB | 451 / 435 MB |
| Dirty, max | 1 MB | 4 MB | 8 MB | 5 MB |
| Frames lapped | | 0 of 120 | 0 of 926 | 0 of 184 |

- Saving cost blah2 nothing measurable, even with three readers at once.
- The card wrote 30-63 MB/s with an `fsync` per frame, 2-4 times the 16 MB/s
  the radar produces. The whole readable ring, 46 frames (368 MB, 23 s), saved
  in 5.8-8.2 s with none lapped, every time.
- The scanner copied all 706 frames it saw, none missed, busy 3.8 s in 5 min.
- Saving with an `fsync` per frame keeps dirty page cache under 10 MB, so the
  writes do not take RAM from the radar. MemAvailable fell about 25-30 MB per
  reader process.

### Six-hour soak, owl-ded9, 2026-11-30

`blah2:iqcache-0ee08aa`, the branch with main merged in (so including PR #87's
single-thread Ambiguity), `nCpi: 48`, the same config as above. Two readers ran
throughout: a scanner reading every new frame, and a saver writing the newest
20 frames to `/data` with an `fsync` per frame every 10 minutes. Sampled every
30 s for 6.0 h.

| Half hour from start | 0-0.5 | 1.0-1.5 | 2.0-2.5 | 3.0-3.5 | 4.5-5.0 | 5.5-6.0 |
| --- | --- | --- | --- | --- | --- | --- |
| Throughput (CPI/s) | 2.000 | 2.000 | 2.000 | 2.000 | 2.000 | 2.000 |
| blah2 CPU (% of one core) | 82% | 82% | 82% | 82% | 82% | 82% |
| blah2 RSS | 556 MB | 556 MB | 556 MB | 556 MB | 556 MB | 556 MB |
| Shmem | 458 MB | 458 MB | 458 MB | 458 MB | 458 MB | 458 MB |
| MemAvailable, mean / min | 477 / 453 MB | 471 / 431 MB | 445 / 423 MB | 442 / 423 MB | 437 / 371 MB | 434 / 412 MB |

- Real time held for the whole run: 2.0000 CPI/s overall, one blah2 process, no
  restart, no OOM line in the kernel log.
- The scanner read all 43,246 frames (the 46 readable at its start plus
  2 CPI/s for 6 h), none lapped and none missed. The saver saved 36 of 36
  bursts, 720 frames, none lapped, at 38-64 MB/s, at most 4.3 s a burst.
- `iq_cache` averaged 12.7 ms (maximum 25.1 ms).
- blah2's RSS and Shmem did not move by 1 MB, so the cache does not leak.
  MemAvailable eased about 40 MB over the run and dipped to 371 MB once.
  blah2 was not the cause. Its private memory (RssAnon) stayed at 187 MB, and
  the readers' large RSS is the shared file, already counted in Shmem. After
  the run, with the cache and readers gone, MemAvailable was 868 MB, within
  about 20 MB of the starting level plus the 366 MiB file and the two readers.
  So the drift was page cache, not memory lost.
- blah2 CPU fell from about 110% to 82% because of PR #87, not the cache.

## Not done yet

- **retina-node:** mount `/dev/shm:/dev/shm:ro` into each reader's container
  (containers otherwise get a private 64 MB `/dev/shm`), and set
  `BLAH2_IMAGE` for blah2 so the header carries the image tag.
- **Consumers:** retina-tracker (what triggers a capture, how much to keep, the
  SD card's 24 GB), retina-telemetry.
- **CI for the Python reader:** `test/shm/run.sh` needs numpy, which the build
  image does not have, so it is run by hand for now.
- **`refresh()` while blah2 restarts.** If the file is missing or still
  initialising, `refresh()` raises (`FileNotFoundError` or `LayoutError`) and
  leaves the reader closed. A long-running reader has to catch that and retry.
  The reader API should handle it itself.

## Replay reproduces the live output

Each CPI's map and detections depend only on that CPI's samples and the config.
No processing stage carries state between CPIs, every FFTW plan uses
`FFTW_ESTIMATE`, and the thread counts are fixed in code. So a cached frame run
offline through the same chain reproduces the live output. The header carries
the config and image tag replay needs.

**Confirmed on owl-ded9, 2026-11-24**, replaying with `blah2_replay` on the same
image as the live radar, against the map and detections blah2-api served at the
same timestamps:

| Check | Result |
| --- | --- |
| Map JSON, replay vs live | 138 of 138 byte-identical |
| Detections, replay vs live (delay, Doppler, SNR) | 134 of 134 frames identical, 911 detections |
| Raw complex map, replay vs replay | 60 of 60 bit-identical |
| Raw complex map, `OPENBLAS_NUM_THREADS=1` vs default (4) | 60 of 60 bit-identical |

No frame differed and no clutter filter failed.

**Confirmed again on 2026-11-30** after main was merged in (PR #87 changed
Ambiguity's thread count and batching): 120 of 120 maps byte-identical, 120 of
120 detection sets identical (533 detections), and two replays identical.

`blah2_replay` does it. It ships in the blah2 image beside `blah2`:

```bash
# frames saved by blah2_iq.IqCache.save(), one file per CPI, named <timestamp>.iq;
# config.yml is the header's config text (IqCache.config_text)
/opt/blah2/bin/blah2_replay config.yml outdir frames/*.iq
```

For each frame it writes `<timestamp>.map.json` and `<timestamp>.detection.json`,
the same strings blah2 sends to blah2-api, and prints `<timestamp> ok
<nDetections> <hash>`. The hash covers the map's raw complex values, so two
replays can be compared bit for bit, not just to the JSON's two decimal places.
A frame whose clutter filter fails prints `filter_failed` and writes nothing,
as live blah2 publishes nothing for it. Centroid's own "Detection dropped"
message also goes to stdout, as it does in blah2; skip lines without `ok`.
Replay is a test and investigation tool: one replay process takes about
0.5-0.7 s per frame on a Pi 5 and a few hundred MB of RAM, so it is not for running
alongside the radar in production.

`src/blah2_replay.cpp` repeats the chain in `src/blah2.cpp`: the same
construction order, FFTW thread counts and stage order. A change to one must
be made to the other.

Conditions and limits:

- **Hardware and build.** Off the Pi 5, or on a different build, expect very
  close output, not identical: cells near the CFAR threshold can flip. The
  OpenBLAS thread count does not matter (above), but other CPUs, compilers and
  library versions are untested.
- **Not reproduced:** retina-tracker (it keeps state across CPIs), ADS-B truth
  (a live external feed), blah2-api's max-hold (a rolling 20-frame window) and
  the timing figures. retina-telemetry sends tracks and ADS-B tags per CPI, but
  drops frames by design, so not every cached CPI has a telemetry frame.
- **The `.iq` recorder and `capture.replay` cannot stand in for this cache.**
  Replay discards samples whenever the capture buffer is full, so its output
  depends on processing speed. The recorder also stores the continuous stream
  with no CPI boundaries or timestamps.

## Measuring the cost

blah2 runs at about 100% duty and is limited by memory bandwidth. At 100% duty
the `duty_cycle` figure is capped, so it cannot show slack being used up.
Measure the `iq_cache` stage and the stages either side of it, throughput by
nCpi advance over a fixed window, blah2 RSS and MemAvailable. Run A-B-A on
owl-ded9 (no illuminator, so a safe test target), with the image swapped by hand
(never by publishing a tag) and only the `blah2` container recreated.
