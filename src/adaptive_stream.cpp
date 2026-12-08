/**
 * @file src/adaptive_stream.cpp
 * @brief Definitions for adapting video bitrate and FEC to network conditions during a stream.
 */
// standard includes
#include <algorithm>
#include <cmath>
#include <cstdlib>

// local includes
#include "adaptive_stream.h"

using namespace std::literals;

namespace adaptive_stream {
  namespace {
    constexpr int MAX_FEC_PERCENTAGE = 50;  ///< Highest FEC percentage chosen by adaptation.
    constexpr int FEC_PER_LOSS_PERCENT = 3;  ///< FEC points added per percent of packet loss.
    constexpr int FEC_STEP_ON_FRAME_LOSS = 10;  ///< FEC points added when a frame was unrecoverable.
    constexpr int FEC_DECAY_STEP = 2;  ///< FEC points removed per interval once loss stops.
    // Measured on mobile data: loss stayed at 0.4-1% whatever the bitrate, so moderate loss is left to FEC.
    constexpr int CONGESTION_LOSS_PERCENT = 15;  ///< Packet loss treated as congestion on its own.
    constexpr std::uint32_t MIN_RTT_MARGIN_MS = 40;  ///< Smallest RTT rise over baseline treated as queueing.
    constexpr int RTT_HIGH_STEPS = 2;  ///< Consecutive high-RTT intervals needed, so one jitter spike is ignored.
    constexpr double DECREASE_FACTOR = 0.8;  ///< Budget multiplier on congestion.
    constexpr double INCREASE_FACTOR = 1.1;  ///< Budget multiplier while stable.
    constexpr double MIN_BUDGET_KBPS = 2000;  ///< Budget floor, unless the negotiated bitrate is lower.
    constexpr int MIN_REPORTED_CHANGE_PERCENT = 3;  ///< Smaller bitrate changes are not sent to the encoder.
    constexpr auto RTT_WINDOW = 10s;  ///< Length of each RTT baseline window.
    constexpr auto DECREASE_INTERVAL = 1s;  ///< Minimum time between budget decreases.
    constexpr auto INCREASE_INTERVAL = 2s;  ///< Minimum stable time before each budget increase.
    constexpr double REDUCE_FRAMERATE_BELOW = 0.4;  ///< Budget share of the maximum that halves the framerate.
    constexpr double RESTORE_FRAMERATE_ABOVE = 0.6;  ///< Budget share of the maximum that restores the framerate.
    constexpr int MIN_REDUCED_FRAMERATE = 30;  ///< Streams at or below 2x this framerate are halved no lower than it.
  }  // namespace

  controller_t::controller_t(int encoder_bitrate_kbps, int base_fec_percentage, int framerate):
      max_encoder_kbps(encoder_bitrate_kbps),
      base_fec(std::max(base_fec_percentage, 0)),
      adapt_fec(base_fec <= 80),  // Matches rtsp.cpp, which only budgets for FEC up to 80%.
      max_budget_kbps(adapt_fec ? encoder_bitrate_kbps * 100.0 / (100 - base_fec) : encoder_bitrate_kbps),
      min_budget_kbps(std::min(max_budget_kbps, std::max(MIN_BUDGET_KBPS, max_budget_kbps / 10))),
      budget_kbps(max_budget_kbps),
      fec(base_fec),
      last_sent_kbps(encoder_bitrate_kbps),
      max_framerate(framerate),
      reduced_framerate(std::min(framerate, std::max(MIN_REDUCED_FRAMERATE, framerate / 2))),
      framerate(framerate) {
  }

  int controller_t::fec_percentage() const {
    return fec;
  }

  int controller_t::encoder_bitrate() const {
    const double share = adapt_fec ? (100 - fec) / 100.0 : 1.0;
    return std::min(max_encoder_kbps, static_cast<int>(std::lround(budget_kbps * share)));
  }

  decision_t controller_t::update(const sample_t &sample, std::chrono::steady_clock::time_point now) {
    // Baseline RTT is the lowest RTT of the current and previous windows, so it follows route changes.
    if (sample.rtt_ms) {
      if (now - rtt_window_start >= RTT_WINDOW) {
        rtt_min_previous = rtt_min_current;
        rtt_min_current = 0;
        rtt_window_start = now;
      }
      if (!rtt_min_current || sample.rtt_ms < rtt_min_current) {
        rtt_min_current = sample.rtt_ms;
      }
    }
    const auto base_rtt = rtt_min_previous ? std::min(rtt_min_current, rtt_min_previous) : rtt_min_current;
    const auto margin = std::max(MIN_RTT_MARGIN_MS, base_rtt / 2);
    rtt_high_steps = sample.rtt_ms && base_rtt && sample.rtt_ms > base_rtt + margin ? rtt_high_steps + 1 : 0;
    const bool rtt_high = rtt_high_steps >= RTT_HIGH_STEPS;
    const bool rtt_calm = !sample.rtt_ms || sample.rtt_ms <= base_rtt + margin / 2;

    const int loss_percent = sample.packets_sent ?
                               static_cast<int>(std::min<std::uint64_t>(100, (std::uint64_t {sample.packets_lost} * 100 + sample.packets_sent - 1) / sample.packets_sent)) :
                               0;

    if (adapt_fec) {
      const int max_fec = std::max(base_fec, MAX_FEC_PERCENTAGE);
      int target = std::clamp(base_fec + FEC_PER_LOSS_PERCENT * loss_percent, base_fec, max_fec);
      if (sample.frames_lost) {
        target = std::max(target, std::min(fec + FEC_STEP_ON_FRAME_LOSS, max_fec));
      }
      fec = target > fec ? target : std::max(target, fec - FEC_DECAY_STEP);
    }

    const bool congested = rtt_high || loss_percent >= CONGESTION_LOSS_PERCENT;
    if (congested) {
      if (now - last_decrease >= DECREASE_INTERVAL) {
        budget_kbps = std::max(min_budget_kbps, budget_kbps * DECREASE_FACTOR);
        last_decrease = now;
        last_change = now;
      }
    } else if (rtt_calm && budget_kbps < max_budget_kbps && now - last_change >= INCREASE_INTERVAL) {
      budget_kbps = std::min(max_budget_kbps, budget_kbps * INCREASE_FACTOR);
      last_change = now;
    }

    const int old_framerate = framerate;
    if (budget_kbps <= max_budget_kbps * REDUCE_FRAMERATE_BELOW) {
      framerate = reduced_framerate;
    } else if (budget_kbps >= max_budget_kbps * RESTORE_FRAMERATE_ABOVE) {
      framerate = max_framerate;
    }

    const int bitrate = encoder_bitrate();
    const bool changed = framerate != old_framerate ||
                         std::abs(bitrate - last_sent_kbps) * 100 >= last_sent_kbps * MIN_REPORTED_CHANGE_PERCENT ||
                         (bitrate == max_encoder_kbps && last_sent_kbps != max_encoder_kbps);
    if (changed) {
      last_sent_kbps = bitrate;
    }
    return {fec, bitrate, framerate, changed};
  }
}  // namespace adaptive_stream
