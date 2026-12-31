#include "Capture.h"
#include "rspduo/RspDuo.h"
#include "data/TuningLog.h"
#include "process/utility/TuneState.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <cstdio>
#include <httplib.h>

// constants
const std::string Capture::VALID_TYPE[1] = {"RspDuo"};

// How many times one retune generation is attempted before being given up
// on. A pending retune is re-attempted on every poll until it succeeds, so
// some cap is needed; a few attempts still absorb a transient failure
// (device momentarily busy) without holding the radio hostage to a request
// it will never accept.
static const int MAX_RETUNE_ATTEMPTS = 3;

// constructor
Capture::Capture(std::string _type, uint32_t _fs, uint32_t _fc, std::string _path)
{
  type = _type;
  fs = _fs;
  fc = _fc;
  path = _path;
  replay = false;
  saveIq = false;
}

void Capture::process(IqData *buffer1, IqData *buffer2, c4::yml::NodeRef config,
  std::string ip_capture, uint16_t port_capture, bool verbose)
{
  std::cout << "Setting up device " + type << std::endl;

  device = factory_source(type, config, verbose);

  // capture status thread
  std::thread t1([&]{
    while (true)
    {
      httplib::Client cli("http://" + ip_capture + ":" 
        + std::to_string(port_capture));
      httplib::Result res = cli.Get("/capture");

      // No answer (the API is restarting or down) leaves res null, and
      // reading it crashed blah2 on every API restart. Keep the current state
      // until the API answers again, as the retune thread below already does.
      if (!res || res->status != 200)
      {
        sleep(1);
        continue;
      }

      // if capture status changed
      if ((res->body == "true") != saveIq)
      {
        saveIq = res->body == "true";
        if (saveIq)
        {
          device->open_file();
        }
        else
        {
          device->close_file();
        }
      }
      sleep(1);
    }
  });

  // retune poll thread: applies live fc/gain changes requested via the API
  // and reports per-tuner RF overload state back to it
  std::thread tRetune([&]{
    bool lastOverloadA = false;
    bool lastOverloadB = false;
    unsigned long lastOverloadCountA = 0;
    unsigned long lastOverloadCountB = 0;
    bool overloadReported = false;
    auto lastRfStatusPost = std::chrono::steady_clock::now();
    // the tuning of the last live retune that succeeded, reported back if the
    // API's generation goes backwards (see below)
    bool haveApplied = false;
    unsigned int appliedFc = 0;
    int appliedGainA = 0, appliedGainB = 0, appliedLnaState = 0;

    while (true)
    {
      httplib::Client cli("http://" + ip_capture + ":"
        + std::to_string(port_capture));

      // check for a pending retune request
      httplib::Result res = cli.Get("/capture/retune");
      if (res && res->status == 200)
      {
        long generation = 0;
        unsigned int newFc = 0;
        int newGainA = 0, newGainB = 0, newLnaState = 0;
        const bool parsed = sscanf(res->body.c_str(), "%ld,%u,%d,%d,%d",
          &generation, &newFc, &newGainA, &newGainB, &newLnaState) == 5;

        // blah2-api keeps its generation counter in memory and starts again
        // from 0 when it restarts, while blah2 now outlives it and remembers
        // the generation it last applied. Without this, every request up to
        // that number would be skipped as already applied. It also goes back
        // to 0 when the API stops offering a generation blah2 gave up on;
        // resetting then is harmless, as that generation is never offered
        // again. The radio's real tuning is reported as generation 0, which
        // no requester mistakes for the ack of its own request, so the API
        // learns what the radio is on. Known gap: a restarted API that
        // reaches exactly the old generation before this thread polls is
        // not detected.
        if (parsed && generation < lastAppliedRetuneGeneration)
        {
          std::cerr << "[Capture] blah2-api retune generation went back from "
            << lastAppliedRetuneGeneration << " to " << generation
            << " (API restarted, or a retune was given up): re-syncing"
            << std::endl;
          lastAppliedRetuneGeneration = 0;
          attemptedRetuneGeneration = 0;
          retuneAttempts = 0;
          if (haveApplied)
          {
            auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::system_clock::now().time_since_epoch()).count();
            cli.Post("/capture/retune/ack", "0,"
              + std::to_string(appliedFc) + ","
              + std::to_string(appliedGainA) + ","
              + std::to_string(appliedGainB) + ","
              + std::to_string(appliedLnaState) + ","
              + std::to_string(now), "text/plain");
          }
        }

        if (parsed && generation > 0
            && generation > lastAppliedRetuneGeneration
            // A pending retune is offered from the moment this thread starts,
            // which on a restarted blah2 is before the device is open. Wait
            // for it rather than spend the attempts: three polls 250 ms apart
            // used to retire the API's live tuning before the device was up.
            && device->ready())
        {
          if (generation != attemptedRetuneGeneration)
          {
            attemptedRetuneGeneration = generation;
            retuneAttempts = 0;
          }
          ++retuneAttempts;

          bool fcChanged = false;
          // The device applies the change while retune() is still running
          // (tuner A, then tuner B), so samples that arrive meanwhile
          // straddle the two tunings. The capture callback drops them while
          // this is set.
          g_tuneState.retuning.store(true);
          bool retuned = device->retune(newFc, newGainA, newGainB,
            newLnaState, fcChanged);
          // Samples left in the rings were taken before the retune began.
          // Drop them, then end the retune window and raise the fc latch
          // under the same locks, so the first CPI extracted afterwards is
          // built only from samples taken after the retune.
          buffer1->lock();
          buffer2->lock();
          buffer1->clear();
          buffer2->clear();
          if (retuned && fcChanged)
          {
            g_tuneState.currentFc.store(newFc);
            g_tuneState.fcChanged.store(true);
          }
          g_tuneState.retuning.store(false);
          // Taken under the locks, before any new sample can arrive, so every
          // frame pulled before this time predates the retune and every frame
          // after it is pulled at least one CPI later (docs/iq-cache.md).
          const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
          buffer2->unlock();
          buffer1->unlock();

          if (retuned)
          {
            lastAppliedRetuneGeneration = generation;
            retuneAttempts = 0;
            fc = newFc;
            haveApplied = true;
            appliedFc = newFc;
            appliedGainA = newGainA;
            appliedGainB = newGainB;
            appliedLnaState = newLnaState;
            g_tuningLog.add_retune(static_cast<uint64_t>(now), generation, newFc,
              newGainA, newGainB, newLnaState);
            std::string ack = std::to_string(generation) + ","
              + std::to_string(newFc) + ","
              + std::to_string(newGainA) + ","
              + std::to_string(newGainB) + ","
              + std::to_string(newLnaState) + ","
              + std::to_string(now);
            cli.Post("/capture/retune/ack", ack, "text/plain");
          }
          else
          {
            std::cerr << "[Capture] Retune generation " << generation
              << " rejected (attempt " << retuneAttempts << " of "
              << MAX_RETUNE_ATTEMPTS << ")" << std::endl;

            if (retuneAttempts >= MAX_RETUNE_ATTEMPTS)
            {
              // Stop here rather than re-attempting on every poll forever.
              // A retune the device will not take is usually one it cannot
              // take - most often the requested tuning saturates the front
              // end, which makes the SDRplay API stop answering control
              // calls, so retrying the same values cannot recover it and
              // only holds the device down. Marking it applied locally
              // retires it for this process; the POST retires it in the API
              // too, without which a restarted blah2 would start its own
              // attempt count from zero and pick the same request up again.
              // No ack is sent: the requester still correctly sees this
              // generation as never applied.
              lastAppliedRetuneGeneration = generation;
              std::cerr << "[Capture] Abandoning retune generation "
                << generation << " after " << retuneAttempts
                << " failed attempts" << std::endl;
              cli.Post("/capture/retune/reject",
                std::to_string(generation) + "," + std::to_string(retuneAttempts),
                "text/plain");
            }
          }
        }
      }

      // report overload state on change, with a periodic heartbeat so the
      // consumer can detect staleness
      bool overloadA = false, overloadB = false;
      if (device->get_overload(overloadA, overloadB))
      {
        // Onset counts ride along with the level. The level alone is not
        // enough for a consumer deciding whether an operating point clips:
        // this loop only samples every 250ms and the device recovers faster
        // than that, so a whole overload episode can begin and end with the
        // level reading false at both ends. The counts are incremented in
        // the driver's event callback, so they capture every episode
        // regardless of when anyone looks.
        unsigned long countA = 0, countB = 0;
        device->get_overload_counts(countA, countB);

        auto sinceLastPost = std::chrono::steady_clock::now() - lastRfStatusPost;
        if (!overloadReported || overloadA != lastOverloadA
            || overloadB != lastOverloadB
            // A changed count with an unchanged level is precisely the
            // missed-episode case, and must still be published promptly.
            || countA != lastOverloadCountA || countB != lastOverloadCountB
            || sinceLastPost > std::chrono::seconds(2))
        {
          auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
          std::string body = std::string(overloadA ? "1" : "0") + ","
            + (overloadB ? "1" : "0") + "," + std::to_string(now) + ","
            + std::to_string(countA) + "," + std::to_string(countB);
          if (cli.Post("/capture/overload-status", body, "text/plain"))
          {
            lastOverloadA = overloadA;
            lastOverloadB = overloadB;
            lastOverloadCountA = countA;
            lastOverloadCountB = countB;
            overloadReported = true;
            lastRfStatusPost = std::chrono::steady_clock::now();
          }
        }
      }

      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  });

  // peak dBFS reporting thread: independent of the capture-status thread
  // above (one thread per concern) — reports live per-tuner signal level
  // to blah2_api every second, no on-change/heartbeat logic needed since
  // it's a continuous value, not a rare state transition
  std::thread tPeakStatus([&]{
    while (true)
    {
      httplib::Client cli("http://" + ip_capture + ":"
        + std::to_string(port_capture));

      double dbfsA = 0, dbfsB = 0;
      if (device->get_peak_dbfs(dbfsA, dbfsB))
      {
        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count();
        std::string body = std::to_string(dbfsA) + ","
          + std::to_string(dbfsB) + "," + std::to_string(now);
        cli.Post("/capture/rf-status", body, "text/plain");
      }

      sleep(1);
    }
  });

  if (!replay)
  {
    device->start();
    device->process(buffer1, buffer2);
  }
  else
  {
    device->replay(buffer1, buffer2, file, loop);
  }
  t1.join();
  tRetune.join();
  tPeakStatus.join();
}

std::unique_ptr<Source> Capture::factory_source(const std::string& type, c4::yml::NodeRef config, bool verbose)
{
    // SDRplay RSPduo
    if (type == VALID_TYPE[0])
    {
        int agcSetPoint = 0, bandwidthNumber = 0, gainReductionA = 0, gainReductionB = 0, lnaState = 0;
        bool dabNotch = false, rfNotch = false;
        config["agcSetPoint"] >> agcSetPoint;
        config["bandwidthNumber"] >> bandwidthNumber;
        config["gainReduction"][0] >> gainReductionA;
        config["gainReduction"][1] >> gainReductionB;
        config["lnaState"] >> lnaState;
        config["dabNotch"] >> dabNotch;
        config["rfNotch"] >> rfNotch;
        return std::make_unique<RspDuo>(type, fc, fs, path, &saveIq,
          agcSetPoint, bandwidthNumber, gainReductionA, gainReductionB, lnaState,
          dabNotch, rfNotch, verbose);
    }

    // handle unknown type
    std::cerr << "Error: Source type does not exist." << std::endl;
    return nullptr;
}

void Capture::set_replay(bool _loop, std::string _file)
{
  replay = true;
  loop = _loop;
  file = _file;
}
