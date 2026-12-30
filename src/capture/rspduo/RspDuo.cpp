#include "RspDuo.h"
#include "data/TuningLog.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <fstream>
#include <unordered_map>
#include <iostream>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

// class static constants
const double RspDuo::MAX_FREQUENCY_NR = 2000000000;
const int RspDuo::MIN_AGC_SET_POINT_NR = -72;        // min agc set point
const int RspDuo::MIN_GAIN_REDUCTION_NR = 20;        // min gain reduction
const int RspDuo::MAX_GAIN_REDUCTION_NR = 59;        // max gain reduction
const int RspDuo::MIN_LNA_STATE_NR = 1;              // min lna state
const int RspDuo::MAX_LNA_STATE_NR = 9;              // max lna state
const int RspDuo::DEF_SAMPLE_RATE_NR = 2000000;      // default sample rate

// global variables (SDRPlay)
sdrplay_api_DeviceT *chosenDevice = NULL;
sdrplay_api_DeviceT devs[1023];
sdrplay_api_DeviceParamsT *deviceParams = NULL;
sdrplay_api_ErrT err;
sdrplay_api_CallbackFnsT cbFns;
sdrplay_api_RxChannelParamsT *chParams;
// serialises sdrplay_api_Update() calls from blah2's own threads: process()
// (start-up re-stage and overload acks) and the retune-poll thread (retune()).
// Never taken inside an SDRplay callback - see event_callback().
std::mutex sdrplay_update_mutex;
// Tuners with an overload event still to acknowledge, as a bitmask of
// sdrplay_api_TunerSelectT (A=1, B=2). Set by event_callback(), cleared and
// acked by send_overload_acks().
std::atomic<int> overload_ack_pending_fg{0};
// true once initialise_device() has run and the device accepts live updates
std::atomic<bool> device_ready_fg{false};
// per-tuner RF overload state from sdrplay_api_PowerOverloadChange events
std::atomic<bool> overload_a_fg{false};
std::atomic<bool> overload_b_fg{false};
// Monotonic count of overload *onsets* per tuner. The flags above are a
// level, and a consumer polling them can only ever sample: this device
// routinely clips and recovers within a fraction of a second, so a
// detect/correct pair that completes between two polls is invisible in the
// level while being exactly the condition worth knowing about. Measured on a
// live node: 9 detect/correct cycles inside 90s, with every level sample in
// that window reading false. Counters are incremented here, in the driver's
// own event callback, rather than derived by watching the flags change --
// anything that samples can miss an event, including the 250ms capture-status
// loop that publishes them. They count transitions into overload, not
// Overload_Detected events: the ack is deferred (see event_callback()), and
// the API repeats an unacknowledged event about every 125 ms.
std::atomic<unsigned long> overload_count_a_fg{0};
std::atomic<unsigned long> overload_count_b_fg{0};
// Monotonic count of samples per channel the driver lost, see
// count_lost_samples()
std::atomic<uint64_t> lost_samples_nr{0};

// global variables
FILE *file_replay = NULL;
short *buffer_16_ar = NULL;
std::string file;
short max_a_nr = 0;
short max_b_nr = 0;
// per-tuner peak sample magnitude since the last get_peak_dbfs() read, used
// to compute a continuous saturation-margin readout (0 dBFS = full scale,
// always on regardless of stats_fg/verbose, unlike max_a_nr/max_b_nr above)
static const double FULL_SCALE_NR = 32767.0;
std::atomic<short> peak_hold_a_fg{0};
std::atomic<short> peak_hold_b_fg{0};
std::atomic<bool> run_fg{true};
bool stats_fg = true;
bool *capture_fg;
std::ofstream* saveIqFileLocal;
IqData *buffer1;
IqData *buffer2;

void (*RspDuo::fatal_handler)() = nullptr;

// where RspDuo cannot carry on: the fatal handler if one is set, then exit(1)
[[noreturn]] static void fatal()
{
  if (RspDuo::fatal_handler != nullptr)
  {
    RspDuo::fatal_handler();
  }
  exit(1);
}

void RspDuo::halt()
{
  run_fg = false;
}

// constructor
RspDuo::RspDuo(std::string _type, uint32_t _fc,
  uint32_t _fs, std::string _path, bool *_saveIq,
  int _agcSetPoint, int _bandwidthNumber,
  int _gainReductionA, int _gainReductionB, int _lnaState,
  bool _dabNotch, bool _rfNotch, bool _verbose, bool _usbBulk)
  : Source(_type, _fc, _fs, _path, _saveIq)
{
  // runs even if halt() stopped an earlier RspDuo
  run_fg = true;
  stats_fg = _verbose;
  std::unordered_map<int, int> decimationMap = {
    {2000000, 1},
    {1000000, 2},
    {500000, 4},
    {250000, 8},
    {125000, 16},
    {62500, 32}
  };
  std::unordered_map<int, sdrplay_api_Bw_MHzT> ifBandwidthMap = {
    {2000000, sdrplay_api_BW_1_536},
    {1000000, sdrplay_api_BW_0_600},
    {500000, sdrplay_api_BW_0_300},
    {250000, sdrplay_api_BW_0_200},
    {125000, sdrplay_api_BW_0_200},
    {62500, sdrplay_api_BW_0_200}
  };
  std::unordered_map<int, sdrplay_api_If_kHzT> ifModeMap = {
    {2000000, sdrplay_api_IF_1_620},
    {1000000, sdrplay_api_IF_1_620},
    {500000, sdrplay_api_IF_1_620},
    {250000, sdrplay_api_IF_1_620},
    {125000, sdrplay_api_IF_1_620},
    {62500, sdrplay_api_IF_1_620}
  };
  nDecimation = decimationMap[fs];
  bwType = ifBandwidthMap[fs];
  ifType = ifModeMap[fs];
  usb_bulk_fg = _usbBulk;
  replay_mode_fg = false;
  reported_fc_nr = _fc;
  capture_fg = saveIq;
  saveIqFileLocal = &saveIqFile;
  agc_bandwidth_nr = _bandwidthNumber;
  agc_set_point_nr = _agcSetPoint;
  gain_reduction_nr_a = _gainReductionA;
  gain_reduction_nr_b = _gainReductionB;
  lna_state_nr = _lnaState;
  rf_notch_fg = _rfNotch;
  dab_notch_fg = _dabNotch;
}

void RspDuo::start()
{
  open_api();
  get_device();
  set_device_parameters();
  validate();
}

void RspDuo::stop()
{
  uninitialise_device();
}

bool RspDuo::get_peak_dbfs(double &dbfsA, double &dbfsB)
{
  short peakA = peak_hold_a_fg.exchange(0);
  short peakB = peak_hold_b_fg.exchange(0);
  dbfsA = 20 * std::log10(std::max(peakA, (short)1) / FULL_SCALE_NR);
  dbfsB = 20 * std::log10(std::max(peakB, (short)1) / FULL_SCALE_NR);
  return true;
}

void RspDuo::process(IqData *_buffer1, IqData *_buffer2)
{
  buffer1 = _buffer1;
  buffer2 = _buffer2;
  uint64_t lost_logged_nr = lost_samples_nr.load();

  initialise_device();

  {
    std::lock_guard<std::mutex> lock(sdrplay_update_mutex);

    // Re-stage the per-tuner gain/LNA fields here, after Init().
    //
    // set_device_parameters() already wrote these before Init(), but they
    // do not survive it. Read the structs back immediately after Init()
    // returns and rxChannelB holds channel A's values, not the ones staged
    // for B: stage A gRdB=20 / B gRdB=59 and it reads back 20 / 20
    // (measured on owl, RSPduo, API 3.15). Without re-staging, the Update
    // below reports Success and pushes A's gain to tuner B, silently
    // running surveillance at the reference channel's gain. Confirmed the
    // other way round too - stage A=59 / B=20 and tuner B ends up at 59,
    // so B follows A regardless of what B was configured with.
    //
    // Re-writing the values is the part that matters, not retrying the
    // Update. A sleep(1) before the Update and a background retry thread
    // were both tried and both failed: nothing is wrong with the Update
    // itself, the value it would push is simply gone by the time it runs.
    //
    // This is not specific to gain. Every rxChannelB field tested reads
    // back as channel A's value after Init() (bwType, ifType, decimation,
    // notches and the AGC fields below), so anything that needs to differ
    // per tuner has to be re-staged here and pushed with an Update.
    //
    // A node that overloads at start-up reports it ~25 ms after Init()
    // returns, while this block is mid-way through its ~1 s of Updates. That
    // overload is acked by the control loop below once the block finishes,
    // never from the event callback (see event_callback()).
    deviceParams->rxChannelA->tunerParams.gain.gRdB = gain_reduction_nr_a;
    deviceParams->rxChannelA->tunerParams.gain.LNAstate = lna_state_nr;
    deviceParams->rxChannelB->tunerParams.gain.gRdB = gain_reduction_nr_b;
    deviceParams->rxChannelB->tunerParams.gain.LNAstate = lna_state_nr;

    // update gains after initialization
    if ((err = sdrplay_api_Update(chosenDevice->dev, sdrplay_api_Tuner_A,
                        sdrplay_api_Update_Tuner_Gr,
                        sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success) {
        std::cerr << "Failed to update Tuner A gain: " << sdrplay_api_GetErrorString(err) << std::endl;
        sdrplay_api_Close();
        fatal();
    }

    // A gain update can take seconds (1.3 to 2.7 s measured on a busy Mac), so
    // halt() does not wait for the rest of them.
    if (!run_fg)
    {
      return;
    }

    if ((err = sdrplay_api_Update(chosenDevice->dev, sdrplay_api_Tuner_B,
                      sdrplay_api_Update_Tuner_Gr,
                      sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success) {
        std::cerr << "Failed to update Tuner B gain: " << sdrplay_api_GetErrorString(err) << std::endl;
        sdrplay_api_Close();
        fatal();
    }

    if (!run_fg)
    {
      return;
    }

    // Same re-stage-then-Update pattern as the gain reduction above, and
    // for the same reason: what was staged on rxChannelB before Init() is
    // not what the struct holds afterwards. See the AGC comment in
    // set_device_parameters() for why both tuners get AGC identically.
    deviceParams->rxChannelA->ctrlParams.agc.enable = agc_enable_nr;
    deviceParams->rxChannelB->ctrlParams.agc.enable = agc_enable_nr;
    if (agc_enable_nr != sdrplay_api_AGC_DISABLE)
    {
      int agc_setpoint_dbfs_nr = (0 < agc_set_point_nr) ? 0 : agc_set_point_nr;
      deviceParams->rxChannelA->ctrlParams.agc.setPoint_dBfs = agc_setpoint_dbfs_nr;
      deviceParams->rxChannelB->ctrlParams.agc.setPoint_dBfs = agc_setpoint_dbfs_nr;
    }

    if ((err = sdrplay_api_Update(chosenDevice->dev, sdrplay_api_Tuner_A,
                      sdrplay_api_Update_Ctrl_Agc,
                      sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success) {
        std::cerr << "Failed to update Tuner A AGC: " << sdrplay_api_GetErrorString(err) << std::endl;
        sdrplay_api_Close();
        fatal();
    }

    if ((err = sdrplay_api_Update(chosenDevice->dev, sdrplay_api_Tuner_B,
                      sdrplay_api_Update_Ctrl_Agc,
                      sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success) {
        std::cerr << "Failed to update Tuner B AGC: " << sdrplay_api_GetErrorString(err) << std::endl;
        sdrplay_api_Close();
        fatal();
    }
  }

  device_ready_fg.store(true);

  // control loop: acks overloads every tick, prints stats once a second and
  // lost samples at most once a minute
  const int TICK_MS = 50;
  int tick = 0;
  int lost_log_tick = 0;
  while (run_fg)
  {
    send_overload_acks();
    if (stats_fg && tick % (1000 / TICK_MS) == 0)
    {
      std::cerr << "[RspDuo]" << " max_a_nr: " << max_a_nr << 
        " max_b_nr: " << max_b_nr << std::endl;
      max_a_nr = 0;
      max_b_nr = 0;
    }
    const uint64_t lost_nr = lost_samples_nr.load();
    if (lost_nr != lost_logged_nr && tick >= lost_log_tick)
    {
      std::cerr << "[RspDuo] The driver lost " << lost_nr - lost_logged_nr <<
        " samples per channel, " << lost_nr << " since the start" << std::endl;
      lost_logged_nr = lost_nr;
      lost_log_tick = tick + 60000 / TICK_MS;
    }
    tick++;
    std::this_thread::sleep_for(std::chrono::milliseconds(TICK_MS));
  }
}

void RspDuo::send_overload_acks()
{
  if (!device_ready_fg.load())
  {
    return;
  }
  int pending = overload_ack_pending_fg.exchange(0);
  if (pending == 0)
  {
    return;
  }

  // Waits out any retune() in progress, so an ack never overlaps another
  // Update. A failed ack is not re-queued: the API repeats an unacknowledged
  // event, which sets the flag again.
  std::lock_guard<std::mutex> lock(sdrplay_update_mutex);
  for (sdrplay_api_TunerSelectT tuner : {sdrplay_api_Tuner_A, sdrplay_api_Tuner_B})
  {
    if (!(pending & tuner))
    {
      continue;
    }
    sdrplay_api_ErrT ackErr = sdrplay_api_Update(chosenDevice->dev, tuner,
      sdrplay_api_Update_Ctrl_OverloadMsgAck, sdrplay_api_Update_Ext1_None);
    if (ackErr != sdrplay_api_Success)
    {
      std::cerr << "[RspDuo] Overload ack failed, tuner=" <<
        (tuner == sdrplay_api_Tuner_A ? "sdrplay_api_Tuner_A" : "sdrplay_api_Tuner_B") <<
        ": " << sdrplay_api_GetErrorString(ackErr) << std::endl;
    }
  }
}

bool RspDuo::retune(uint32_t _fc, int _gainReductionA, int _gainReductionB,
  int _lnaState, bool &fcChanged)
{
  fcChanged = false;

  if (!device_ready_fg.load())
  {
    std::cerr << "[RspDuo] Retune rejected: device not ready" << std::endl;
    return false;
  }
  if (_fc < 1 || _fc > MAX_FREQUENCY_NR)
  {
    std::cerr << "[RspDuo] Retune rejected: fc out of range" << std::endl;
    return false;
  }
  if (_gainReductionA < MIN_GAIN_REDUCTION_NR || _gainReductionA > MAX_GAIN_REDUCTION_NR ||
      _gainReductionB < MIN_GAIN_REDUCTION_NR || _gainReductionB > MAX_GAIN_REDUCTION_NR)
  {
    std::cerr << "[RspDuo] Retune rejected: gain reduction out of range" << std::endl;
    return false;
  }
  if (_lnaState < MIN_LNA_STATE_NR || _lnaState > MAX_LNA_STATE_NR)
  {
    std::cerr << "[RspDuo] Retune rejected: lna state out of range" << std::endl;
    return false;
  }

  std::lock_guard<std::mutex> lock(sdrplay_update_mutex);

  const bool changed = (_fc != fc);

  if (replay_mode_fg)
  {
    // No real SDRplay device in replay mode (chosenDevice/deviceParams/
    // chParams are never populated). Simulate a successful retune against
    // local state only, so the ack/TuneState chain is exercisable without
    // hardware.
    fc = _fc;
    gain_reduction_nr_a = _gainReductionA;
    gain_reduction_nr_b = _gainReductionB;
    lna_state_nr = _lnaState;
    fcChanged = changed;
    return true;
  }

  // Which tuners get a gain update. With AGC off the driver takes 1.3 to 2.7 s
  // for each on macOS, also when the gain is unchanged.
  // AGC on: both, every time, as the driver moves their gains itself.
  // AGC off: only a tuner whose gain or LNA state changes, or that an earlier
  // retune still owes one, and both in one update when they go to the same.
  // blah2 on the Pi runs this too: with AGC off it leaves out the updates that
  // would change nothing there as well. The order is the same everywhere.
  const bool agc = (agc_enable_nr != sdrplay_api_AGC_DISABLE);
  if (agc || _lnaState != lna_state_nr)
  {
    gain_due_nr = sdrplay_api_Tuner_Both;
  }
  if (_gainReductionA != gain_reduction_nr_a)
  {
    gain_due_nr |= sdrplay_api_Tuner_A;
  }
  if (_gainReductionB != gain_reduction_nr_b)
  {
    gain_due_nr |= sdrplay_api_Tuner_B;
  }

  if (changed || fc_unsure_fg)
  {
    // Any frequency update copies channel A's gain into rxChannelB, and some
    // (101.6 to 204.64 MHz, 204.64 to 600 MHz) also set tuner B to it
    // (measured, RSPduo, API 3.15.1). The driver does not say which, so B gets
    // its own gain again whenever it differs from A's.
    if (gain_reduction_nr_a != gain_reduction_nr_b)
    {
      gain_due_nr |= sdrplay_api_Tuner_B;
    }
    // rfFreq lives on channel A only; in dual-tuner mode the frequency is
    // shared, so the update targets the device's own tuner selection (Both)
    chParams->tunerParams.rfFreq.rfHz = _fc;
    if ((err = sdrplay_api_Update(chosenDevice->dev, chosenDevice->tuner,
          sdrplay_api_Update_Tuner_Frf,
          sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success)
    {
      std::cerr << "[RspDuo] Retune fc failed: " <<
        sdrplay_api_GetErrorString(err) << std::endl;
      chParams->tunerParams.rfFreq.rfHz = fc;
      fc_unsure_fg = true;
      return false;
    }
    fc_unsure_fg = false;
    fc = _fc;
  }

  // gRdB and LNAstate are both applied via the same Update_Tuner_Gr reason
  // (see SDRplay API Specification 3.14) — LNA state has no independent
  // update reason of its own. It has no per-tuner control on this device,
  // so the same value is written to both channels.
  gain_reduction_nr_a = _gainReductionA;
  gain_reduction_nr_b = _gainReductionB;
  lna_state_nr = _lnaState;
  deviceParams->rxChannelA->tunerParams.gain.gRdB = _gainReductionA;
  deviceParams->rxChannelA->tunerParams.gain.LNAstate = _lnaState;
  deviceParams->rxChannelB->tunerParams.gain.gRdB = _gainReductionB;
  deviceParams->rxChannelB->tunerParams.gain.LNAstate = _lnaState;
  // One update for Tuner_Both gives both tuners channel A's gain in the time
  // of one, so it serves when both go to the same.
  const bool together = !agc && gain_due_nr == sdrplay_api_Tuner_Both
    && _gainReductionA == _gainReductionB;
  for (sdrplay_api_TunerSelectT tuner : {sdrplay_api_Tuner_Both,
    sdrplay_api_Tuner_A, sdrplay_api_Tuner_B})
  {
    if (!(gain_due_nr & tuner) || (tuner == sdrplay_api_Tuner_Both && !together))
    {
      continue;
    }
    // halted, see process()
    if (!run_fg)
    {
      return false;
    }
    if ((err = sdrplay_api_Update(chosenDevice->dev, tuner,
          sdrplay_api_Update_Tuner_Gr,
          sdrplay_api_Update_Ext1_None)) != sdrplay_api_Success)
    {
      std::cerr << "[RspDuo] Retune Tuner " <<
        (together ? "A and B" : tuner == sdrplay_api_Tuner_A ? "A" : "B") <<
        " gain failed: " << sdrplay_api_GetErrorString(err) << std::endl;
      return false;
    }
    gain_due_nr &= ~tuner;
  }

  fcChanged = (fc != reported_fc_nr);
  reported_fc_nr = fc;
  return true;
}

uint32_t RspDuo::get_fc() const
{
  return fc;
}

bool RspDuo::get_overload(bool &overloadA, bool &overloadB)
{
  overloadA = overload_a_fg.load();
  overloadB = overload_b_fg.load();
  return true;
}

bool RspDuo::get_overload_counts(unsigned long &countA, unsigned long &countB)
{
  countA = overload_count_a_fg.load();
  countB = overload_count_b_fg.load();
  return true;
}

uint64_t RspDuo::get_lost_samples() const
{
  return lost_samples_nr.load();
}

bool RspDuo::is_ready() const
{
  return device_ready_fg.load();
}

void RspDuo::replay(IqData *_buffer1, IqData *_buffer2, std::string _file, bool _loop)
{
  buffer1 = _buffer1;
  buffer2 = _buffer2;

  // No real device to update in replay mode. retune() simulates success
  // against local state instead of touching the (uninitialised) SDRplay
  // pointers, so the retune/ack chain is testable without hardware.
  replay_mode_fg = true;
  device_ready_fg.store(true);

  short i1, q1, i2, q2;
  int rv;
  file_replay = fopen(_file.c_str(), "rb");

  while (true)
  {
    rv = fread(&i1, 1, sizeof(short), file_replay);
    if (rv != sizeof(short)) break; 
    rv = fread(&q1, 1, sizeof(short), file_replay);
    if (rv != sizeof(short)) break; 
    rv = fread(&i2, 1, sizeof(short), file_replay);
    if (rv != sizeof(short)) break; 
    rv = fread(&q2, 1, sizeof(short), file_replay);
    if (rv != sizeof(short)) break; 
    buffer1->lock();
    buffer2->lock();
    if (buffer1->get_length() < buffer1->get_n())
    {
      buffer1->push_back({(double)i1, (double)q1});
      buffer2->push_back({(double)i2, (double)q2});
    }
    buffer1->unlock();
    buffer2->unlock();
  }
}

void RspDuo::validate() {
    // validate decimation
    if (nDecimation != 1 && nDecimation != 2 && nDecimation != 4 &&
        nDecimation != 8 && nDecimation != 16 && nDecimation != 32) {
        std::cerr << "Error: Decimation must be in {1, 2, 4, 8, 16, 32}" << std::endl;
        fatal();
    }

    // validate fc
    if (fc < 1 || fc > MAX_FREQUENCY_NR) {
        std::cerr << "Error: Frequency must be between 1 and " << 
          MAX_FREQUENCY_NR << std::endl;
        fatal();
    }

    // validate agc
    if (agc_bandwidth_nr != 0 && agc_bandwidth_nr != 5 && 
      agc_bandwidth_nr != 50 && agc_bandwidth_nr != 100) {
        std::cerr << "Error: AGC bandwidth must be in {0, 5, 50, 100}" << std::endl;
        fatal();
    }
    if (agc_set_point_nr > 0 || agc_set_point_nr < MIN_AGC_SET_POINT_NR) {
        std::cerr << "Error: AGC set point must be between " << 
          MIN_AGC_SET_POINT_NR << " and 0" << std::endl;
        fatal();
    }

    // validate LNA
    if (gain_reduction_nr_a < MIN_GAIN_REDUCTION_NR || gain_reduction_nr_a > MAX_GAIN_REDUCTION_NR) {
        std::cerr << "Error: Gain reduction must be between " << MIN_GAIN_REDUCTION_NR << " and " << MAX_GAIN_REDUCTION_NR << std::endl;
        fatal();
    }
    if (gain_reduction_nr_b < MIN_GAIN_REDUCTION_NR || gain_reduction_nr_b > MAX_GAIN_REDUCTION_NR) {
        std::cerr << "Error: Gain reduction must be between " << MIN_GAIN_REDUCTION_NR << " and " << MAX_GAIN_REDUCTION_NR << std::endl;
        fatal();
    }
    if (lna_state_nr < MIN_LNA_STATE_NR || lna_state_nr > MAX_LNA_STATE_NR) {
        std::cerr << "Error: LNA state must be between " << MIN_LNA_STATE_NR
          << " and " << MAX_LNA_STATE_NR << std::endl;
        fatal();
    }

    // validate notch filters

    // print them out
    std::cerr << "[RspDuo] Print config" << std::endl;
    std::cerr << "fc (Hz)                       : " << fc << std::endl;
    std::cerr << "fs (Hz)                       : " << fs << std::endl;
    std::cerr << "file                          : " << file.c_str() << std::endl;
    std::cerr << "agc_bandwidth_nr (Hz)         : " << agc_bandwidth_nr << std::endl;
    std::cerr << "agc_set_point_nr (dBfs)       : " << agc_set_point_nr << std::endl;
    std::cerr << "gain_reduction_nr_a (dB)      : " << gain_reduction_nr_a << std::endl;
    std::cerr << "gain_reduction_nr_b (dB)      : " << gain_reduction_nr_b << std::endl;
    std::cerr << "lna_state_nr                  : " << lna_state_nr << std::endl;
    std::cerr << "N_DECIMATION                  : " << nDecimation << std::endl;
    std::cerr << "rf_notch_fg                   : " << (rf_notch_fg ? "true" : "false") << std::endl;
    std::cerr << "dab_notch_fg                  : " << (dab_notch_fg ? "true" : "false") << std::endl;
    std::cerr << "usb_bulk_fg                   : " << (usb_bulk_fg ? "true" : "false") << std::endl;
    std::cerr << "stats_fg                      : " << (stats_fg ? "true" : "false") << std::endl;
    std::cerr << "\n";
}

void RspDuo::open_api()
{
  float ver = 0.0;
  // open the sdrplay api
  if ((err = sdrplay_api_Open()) != sdrplay_api_Success)
  {
    std::cerr << "Error: API open failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    fatal();
  }
  // check api versions match
  if ((err = sdrplay_api_ApiVersion(&ver)) != sdrplay_api_Success)
  {
    std::cerr << "Error: Set API version failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }
  if (ver != SDRPLAY_API_VERSION)
  {
    std::cerr << "Error: API versions do not match, local= " << SDRPLAY_API_VERSION << "API= " << ver << std::endl;
    sdrplay_api_Close();
    fatal();
  }
}

void RspDuo::get_device()
{
  unsigned int i;
  unsigned int ndev;
  unsigned int chosenIdx = 0;

  // lock api while device selection is performed
  if ((err = sdrplay_api_LockDeviceApi()) != sdrplay_api_Success)
  {
    std::cerr << "Error: Lock API during device selection failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  // fetch list of available devices
  if ((err = sdrplay_api_GetDevices(devs, &ndev, 
    sizeof(devs) / sizeof(sdrplay_api_DeviceT))) != sdrplay_api_Success)
  {
    std::cerr << "Error: sdrplay_api_GetDevices failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_UnlockDeviceApi();
    sdrplay_api_Close();
    fatal();
  }

  std::cerr << "[RspDuo] MaxDevs=" << sizeof(devs) / 
    sizeof(sdrplay_api_DeviceT) << " NumDevs=" << ndev << std::endl;

  if (ndev == 0)
  {
    std::cerr << "Error: No devices found" << std::endl;
    sdrplay_api_UnlockDeviceApi();
    sdrplay_api_Close();
    fatal();
  }

  // pick first RSPduo
  for (i = 0; i < ndev; i++)
  {
    if (devs[i].hwVer == SDRPLAY_RSPduo_ID)
    {
      chosenIdx = i;
      break;
    }
  }

  if (i == ndev)
  {
    std::cerr << "Error: Could not find RSPduo device to open" << std::endl;
    sdrplay_api_UnlockDeviceApi();
    sdrplay_api_Close();
    fatal();
  }

  chosenDevice = &devs[chosenIdx];
  chosenDevice->tuner = sdrplay_api_Tuner_Both;
  chosenDevice->rspDuoMode = sdrplay_api_RspDuoMode_Dual_Tuner;

  std::cerr << "[RspDuo] Device ID " << chosenIdx << std::endl;
  std::cerr << "[RspDuo] Serial Number " << devs[i].SerNo << std::endl;
  std::cerr << "[RspDuo] Hardware Version " << std::to_string(devs[i].hwVer) << std::endl;
  std::cerr << "[RspDuo] Tuner " << std::hex << chosenDevice->tuner << std::dec << std::endl;
  std::cerr << "[RspDuo] RspDuoMode " << std::hex << chosenDevice->rspDuoMode << std::dec << std::endl;

  // select chosen device
  if ((err = sdrplay_api_SelectDevice(chosenDevice)) != sdrplay_api_Success)
  {
    std::cerr << "Error: Select device failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_UnlockDeviceApi();
    sdrplay_api_Close();
    fatal();
  }

  // unlock api now that device is selected
  if ((err = sdrplay_api_UnlockDeviceApi()) != sdrplay_api_Success)
  {
    std::cerr << "Error: Unlock device API failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  // enable debug logging output
  if ((err = sdrplay_api_DebugEnable(chosenDevice->dev, sdrplay_api_DbgLvl_Verbose)) != sdrplay_api_Success)
  {
    std::cerr << "Error: Debug enable failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  return;
}

void RspDuo::set_device_parameters()
{
  // retrieve device parameters so they can be changed if wanted
  if ((err = sdrplay_api_GetDeviceParams(chosenDevice->dev, &deviceParams)) != sdrplay_api_Success)
  {
    std::cout << "Error: sdrplay_api_GetDeviceParams failed " + 
      std::string(sdrplay_api_GetErrorString(err)) << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  // check for NULL pointer before changing settings
  if (deviceParams == NULL)
  {
    std::cout << "Error: Device parameters pointer is null" << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  // set USB mode
  if (usb_bulk_fg)
  {
    deviceParams->devParams->mode = sdrplay_api_BULK;
  }
  else
  {
    deviceParams->devParams->mode = sdrplay_api_ISOCH;
  }

  chParams = deviceParams->rxChannelA;

  // check for NULL pointer before changing settings
  if (chParams == NULL)
  {
    std::cerr << "Error: Channel parameters pointer is null" << std::endl;
    sdrplay_api_Close();
    fatal();
  }

  // set center frequency
  chParams->tunerParams.rfFreq.rfHz = fc;

  // Set AGC on both tuners, identically and explicitly.
  //
  // Why AGC is a last resort at all. Detection runs off the cross-ambiguity
  // function
  //
  //   CAF(tau, fd) = integral of
  //                    ref(t) . conj(surv(t - tau)) . exp(-j.2.pi.fd.t) dt
  //
  // which assumes the relationship between the two channels is stable
  // across the whole CPI (0.5 s in this config). Fixed per-channel gains
  // are just a constant scale factor outside the integral and cost
  // nothing. AGC replaces that constant with a time-varying g(t) inside
  // the integrand, and a time-varying amplitude weighting inside a
  // Doppler-extracting integral is exactly what broadens the Doppler
  // response and leaks energy into the sidelobes. It spends coherent
  // processing gain, so it costs real detection SNR: worse Pd for a given
  // Pfa. That is also the concrete reason 5 Hz is the gentlest setting and
  // 50/100 Hz are worse - it is how many uncontrolled gain steps land
  // inside one 0.5 s coherent integration window.
  //
  // AGC running on both channels is worse than on one. Reference sees a
  // strong and relatively stable direct path; surveillance sees a weak,
  // noisier mix of leakage, echoes and noise, and chases a different
  // setpoint. The two loops therefore fluctuate independently, and two
  // uncorrelated fluctuations compound (roughly additive in variance in
  // dB) rather than averaging out.
  //
  // It is kept anyway, on both tuners, because clipping is categorically
  // worse than smearing: a saturated ADC destroys the waveform outright,
  // whereas AGC only degrades it. AGC is only ever reached as a last
  // resort, after manual gain/LNA tuning has already failed to find safe
  // values (see Auto-Calibrate's AGC fallback in retina-gui). At that
  // point surveillance is on a fixed guess already known not to work, and
  // leaving it exposed to the one unrecoverable failure mode is the worse
  // trade.
  //
  // Both channels are written explicitly rather than left to the driver.
  // rxChannelB's agc.enable defaults to sdrplay_api_AGC_50HZ with a -60
  // dBFS setpoint (see sdrplay_api_control.h), so configuring channel A
  // alone leaves surveillance running an AGC loop nobody asked for,
  // against a setpoint nobody chose. Measured live: with AGC configured
  // through channel A only, both tuners run their own converging loops,
  // A falling 41 -> 25 dB while B climbs 52 -> 59 dB.
  agc_enable_nr = sdrplay_api_AGC_DISABLE;
  if (agc_bandwidth_nr == 5)
  {
    agc_enable_nr = sdrplay_api_AGC_5HZ;
  }
  else if (agc_bandwidth_nr == 50)
  {
    agc_enable_nr = sdrplay_api_AGC_50HZ;
  }
  else if (agc_bandwidth_nr == 100)
  {
    agc_enable_nr = sdrplay_api_AGC_100HZ;
  }
  deviceParams->rxChannelA->ctrlParams.agc.enable = agc_enable_nr;
  deviceParams->rxChannelB->ctrlParams.agc.enable = agc_enable_nr;
  if (agc_enable_nr != sdrplay_api_AGC_DISABLE)
  {
    int agc_setpoint_dbfs_nr = (0 < agc_set_point_nr) ? 0 : agc_set_point_nr;
    deviceParams->rxChannelA->ctrlParams.agc.setPoint_dBfs = agc_setpoint_dbfs_nr;
    deviceParams->rxChannelB->ctrlParams.agc.setPoint_dBfs = agc_setpoint_dbfs_nr;
  }

  // Stage gain reduction and LNA state for the start of streaming.
  //
  // Both tuners start at the less sensitive of the two configured gain
  // reductions, not at their own values. sdrplay_api_Init() starts streaming
  // with rxChannelB overwritten by rxChannelA's values (see the re-stage in
  // process()), so whatever is staged on A here is what tuner B runs at
  // until process() pushes B's real value. Staged at A's own value, a
  // config like A=20 / B=59 starts surveillance ~39 dB more sensitive than
  // configured, at a gain a calibration run may just have proved overloads
  // it. A live retune never does this (it changes each tuner separately
  // while streaming), so a node could run a tuning cleanly and then fail
  // to come back up on the same tuning after a restart (ClickUp
  // 123zgec4dua). Starting both at the higher reduction means neither
  // tuner is ever more sensitive than configured, at any point; A simply
  // starts a little quieter until process() lowers it. LNA state is shared
  // by both tuners, so the copy cannot make it worse.
  int start_gain_reduction_nr = std::max(gain_reduction_nr_a, gain_reduction_nr_b);
  deviceParams->rxChannelA->tunerParams.gain.gRdB = start_gain_reduction_nr;
  deviceParams->rxChannelA->tunerParams.gain.LNAstate = lna_state_nr;
  deviceParams->rxChannelB->tunerParams.gain.gRdB = start_gain_reduction_nr;
  deviceParams->rxChannelB->tunerParams.gain.LNAstate = lna_state_nr;

  // set decimation and IF frequency and analog bandwidth
  chParams->ctrlParams.decimation.enable = 1;
  chParams->ctrlParams.decimation.decimationFactor = nDecimation;
  chParams->tunerParams.ifType = ifType;
  chParams->tunerParams.bwType = bwType;

  // configure notch filters
  chParams->rspDuoTunerParams.rfNotchEnable = rf_notch_fg;
  chParams->rspDuoTunerParams.rfDabNotchEnable = dab_notch_fg;

  // assign callback functions to be passed to sdrplay_api_Init()
  cbFns.StreamACbFn = _stream_a_callback;
  cbFns.StreamBCbFn = _stream_b_callback;
  cbFns.EventCbFn = _event_callback;

  return;
}

void RspDuo::count_lost_samples(uint32_t firstSampleNum, uint32_t numSamples,
  bool reset)
{
  // The driver numbers every sample, lost ones too (after decimation, in 32
  // bits), so the number running ahead of the samples delivered is the loss.
  //
  // A leap of half a second or more counts only once a second of samples has
  // followed it. The driver hands samples over through a ring of 4096 blocks
  // of 252, 0.52 s at 2 MS/s. When this process falls a whole ring behind, it
  // reads blocks that have been written over and the number leaps forward by a
  // ring; as it catches up, it reads older blocks again and the number falls
  // back. Measured on macOS under load, in both USB modes: most leaps that are
  // taken back last under 150 ms, a few about a second.
  if (reset || !counter.started)
  {
    counter = SampleCounter();
    counter.started = true;
  }
  else
  {
    const int64_t step = static_cast<int32_t>(firstSampleNum - counter.next);
    const int64_t leap = fs / 2;
    counter.ahead += step;
    if (step >= leap)
    {
      counter.leaps.push_back({step, counter.delivered});
    }
    else if (step <= -leap && !counter.leaps.empty())
    {
      counter.leaps.pop_back();
    }
  }
  counter.next = firstSampleNum + numSamples;
  counter.delivered += numSamples;

  while (!counter.leaps.empty()
    && counter.delivered - counter.leaps.front().second > fs)
  {
    counter.leaps.erase(counter.leaps.begin());
  }
  int64_t lost = counter.ahead;
  for (const auto &leap : counter.leaps)
  {
    lost -= leap.first;
  }
  if (lost > counter.counted)
  {
    lost_samples_nr.fetch_add(lost - counter.counted);
    counter.counted = lost;
  }
}

void RspDuo::stream_a_callback(short *xi, short *xq, 
sdrplay_api_StreamCbParamsT *params, unsigned int numSamples, 
unsigned int reset, void *cbContext)
{
  unsigned int i = 0;
  unsigned int j = 0;

  // process stream callback data
  buffer_16_ar = (short int *)malloc(numSamples * 4 * sizeof(short));

  if (buffer_16_ar == NULL)
  {
    std::cout << "Error: stream_a_callback, malloc failed" << std::endl;
    run_fg = false;
    return;
  }

  // IIQQxxxx
  for (i = 0; i < numSamples; i++)
  {
    // add tuner A data
    buffer_16_ar[j++] = xi[i];
    buffer_16_ar[j++] = xq[i];
    // skip tuner B data
    j++;
    j++;
  }

  // find max for stats
  if (stats_fg)
  {
    for (i = 0; i < numSamples; i++)
    {
      if (xi[i] > max_a_nr)
      {
        max_a_nr = xi[i];
      }
    }
  }

  // track peak sample magnitude for the live dBFS readout (always on,
  // independent of stats_fg); ratchet the atomic hold up to this block's
  // peak so it accumulates across every callback until get_peak_dbfs() reads
  // and resets it
  {
    short blockPeak = 0;
    for (i = 0; i < numSamples; i++)
    {
      blockPeak = std::max({blockPeak, (short)std::abs(xi[i]),
        (short)std::abs(xq[i])});
    }
    short prev = peak_hold_a_fg.load();
    while (blockPeak > prev
      && !peak_hold_a_fg.compare_exchange_weak(prev, blockPeak)) {}
  }

  return;
}

void RspDuo::stream_b_callback(short *xi, short *xq,
sdrplay_api_StreamCbParamsT *params, unsigned int numSamples, 
unsigned int reset, void *cbContext)
{
  unsigned int i = 0;
  unsigned int j = 0;

  // xxxxIIQQ
  for (i = 0; i < numSamples; i++)
  {
    // skip tuner A data
    j++;
    j++;
    // add tuner B data
    buffer_16_ar[j++] = xi[i];
    buffer_16_ar[j++] = xq[i];
  }

  // first, so the loss is known by the time the samples after it are
  count_lost_samples(params->firstSampleNum, numSamples, reset != 0);

  // write data to IqData
  buffer1->lock();
  buffer2->lock();
  for (i = 0; i < numSamples*4; i+=4)
  {
    buffer1->push_back({(double)buffer_16_ar[i], (double)buffer_16_ar[i+1]});
    buffer2->push_back({(double)buffer_16_ar[i+2], (double)buffer_16_ar[i+3]});
  }
  buffer1->unlock();
  buffer2->unlock();

  // write data to file
  if (*capture_fg)
  {
    saveIqFileLocal->write(reinterpret_cast<char*>(buffer_16_ar), 
      sizeof(short) * numSamples * 4);
    
    if (!(*saveIqFileLocal))
    {
      std::cout << "Error: stream_b_callback, not enough samples received" << std::endl;
      free(buffer_16_ar);
      run_fg = false;
      return;
    }
  }

  free(buffer_16_ar);

  // find max for stats
  if (stats_fg)
  {
    for (i = 0; i < numSamples; i++)
    {
      if (xi[i] > max_b_nr)
      {
        max_b_nr = xi[i];
      }
    }
  }

  // track peak sample magnitude for the live dBFS readout — see the
  // matching block in stream_a_callback for details
  {
    short blockPeak = 0;
    for (i = 0; i < numSamples; i++)
    {
      blockPeak = std::max({blockPeak, (short)std::abs(xi[i]),
        (short)std::abs(xq[i])});
    }
    short prev = peak_hold_b_fg.load();
    while (blockPeak > prev
      && !peak_hold_b_fg.compare_exchange_weak(prev, blockPeak)) {}
  }

  return;
}

void RspDuo::event_callback(sdrplay_api_EventT eventId, 
sdrplay_api_TunerSelectT tuner, sdrplay_api_EventParamsT *params, 
void *cbContext)
{
  std::string tuner_str = (tuner == sdrplay_api_Tuner_A) ? 
    "sdrplay_api_Tuner_A" : "sdrplay_api_Tuner_B";
  switch (eventId)
  {
  case sdrplay_api_GainChange:
    std::cerr << "[RspDuo] Gain change, tuner=" <<
      (tuner == sdrplay_api_Tuner_Both ? "sdrplay_api_Tuner_Both" : tuner_str) << " ";
    std::cerr << "gRdB=" << params->gainParams.gRdB << " ";
    std::cerr << "lnaGRdB=" << params->gainParams.lnaGRdB << " ";
    std::cerr << "systemGain=" << params->gainParams.currGain << std::endl;
    // An update for sdrplay_api_Tuner_Both reports once, for both tuners.
    for (sdrplay_api_TunerSelectT one : {sdrplay_api_Tuner_A, sdrplay_api_Tuner_B})
    {
      if (!(tuner & one))
      {
        continue;
      }
      g_tuningLog.add_gain_event(
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count()),
        one == sdrplay_api_Tuner_A ? 1 : 2,
        params->gainParams.gRdB, params->gainParams.lnaGRdB,
        params->gainParams.currGain);
    }
    break;

  case sdrplay_api_PowerOverloadChange:
  {
    // Record the event and return. Never call sdrplay_api_Update() or wait
    // on a lock here: the ack is sent by send_overload_acks() from the
    // control loop in process().
    //
    // Acking from this callback deadlocks the API whenever another thread
    // has an Update in flight, which is exactly when overloads arrive (the
    // re-stage straight after Init(), and retune() jumping onto a strong
    // signal). The API serialises Updates, so the ack queues behind the
    // in-flight one, and that one cannot complete while this callback is
    // stuck: streaming stops and every Update fails after 5 s with
    // ServiceNotResponding. Waiting on sdrplay_update_mutex first, or calling
    // Update with no lock at all, both wedged every run on owl. A late ack is
    // harmless: Updates still succeed meanwhile, and the API repeats the event
    // about every 125 ms until it is acked, so repeats are logged and counted
    // only as changes.
    bool detected = (params->powerOverloadParams.powerOverloadChangeType
      == sdrplay_api_Overload_Detected);
    bool changed = false;
    // Count onsets only: a correction is the recovery from an onset already
    // counted, so counting both would double every episode. An event for
    // sdrplay_api_Tuner_Both (seen on Uninit) applies to each tuner.
    if (tuner & sdrplay_api_Tuner_A)
    {
      bool was = overload_a_fg.exchange(detected);
      if (detected && !was) overload_count_a_fg.fetch_add(1);
      changed = changed || (was != detected);
    }
    if (tuner & sdrplay_api_Tuner_B)
    {
      bool was = overload_b_fg.exchange(detected);
      if (detected && !was) overload_count_b_fg.fetch_add(1);
      changed = changed || (was != detected);
    }
    if (changed)
    {
      std::cerr << "[RspDuo] PowerOverloadChange, tuner=" << tuner_str << " ";
      std::cerr << "powerOverloadChangeType=" <<
        (detected ? "sdrplay_api_Overload_Detected" :
        "sdrplay_api_Overload_Corrected") << std::endl;
    }
    overload_ack_pending_fg.fetch_or(tuner & sdrplay_api_Tuner_Both);
    break;
  }

  case sdrplay_api_DeviceRemoved:
    std::cerr << "[RspDuo] Device removed" << std::endl;
    break;

  default:
    std::cerr << "[RspDuo] Unknown event " << eventId << std::endl;
    break;
  }
}

void RspDuo::initialise_device()
{
  counter = SampleCounter();
  // the callbacks get this back as their cbContext
  if ((err = sdrplay_api_Init(chosenDevice->dev, &cbFns, this)) != sdrplay_api_Success)
  {
    std::cerr << "Error: sdrplay_api_Init failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }
}

void RspDuo::uninitialise_device()
{
  device_ready_fg.store(false);
  if ((err = sdrplay_api_Uninit(chosenDevice->dev)) != sdrplay_api_Success)
  {
    std::cerr << "Error: sdrplay_api_Uninit failed " << 
      sdrplay_api_GetErrorString(err) << std::endl;
    sdrplay_api_Close();
    fatal();
  }
  sdrplay_api_ReleaseDevice(chosenDevice);
  sdrplay_api_Close();
}
