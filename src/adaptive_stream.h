/**
 * @file src/adaptive_stream.h
 * @brief Declarations for adapting video bitrate and FEC to network conditions during a stream.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>

namespace adaptive_stream {
  /**
   * @brief Network measurements collected over one adaptation interval.
   */
  struct sample_t {
    std::uint32_t rtt_ms;  ///< Smoothed control-channel round-trip time, or 0 when unknown.
    std::uint32_t packets_sent;  ///< Video packets (data and parity) sent during the interval.
    std::uint32_t packets_lost;  ///< Video packets the client reported missing during the interval.
    std::uint32_t frames_lost;  ///< Frames the client could not recover during the interval.
  };

  /**
   * @brief Settings the stream should use after an adaptation step.
   */
  struct decision_t {
    int fec_percentage;  ///< FEC percentage for the next frames.
    int encoder_bitrate_kbps;  ///< Video encoder bitrate in Kbps.
    int framerate;  ///< Frames per second to encode.
    bool rate_changed;  ///< True when the encoder must be told about a new bitrate or framerate.
  };

  /**
   * @brief Keeps the total video traffic (encoded data plus FEC) under the network's capacity.
   *
   * Lowers the traffic budget when the round-trip time stays above its baseline (queues are
   * filling) or when the client reports very heavy loss, and raises it slowly while the network is
   * stable. FEC rises with packet loss and falls back to the configured value when loss stops.
   * The encoder bitrate is the share of the budget left after FEC. When the budget falls low,
   * the framerate is halved so each frame gets twice the bits and stays sharp.
   */
  class controller_t {
  public:
    /**
     * @brief Start from the bitrate and FEC negotiated for the stream, which are also the maximums.
     *
     * @param encoder_bitrate_kbps Encoder bitrate negotiated at stream start.
     * @param base_fec_percentage Configured FEC percentage.
     * @param framerate Framerate negotiated at stream start.
     */
    controller_t(int encoder_bitrate_kbps, int base_fec_percentage, int framerate);

    /**
     * @brief Process one interval of measurements.
     *
     * @param sample Measurements for the interval that just ended.
     * @param now Current time.
     * @return The FEC percentage, encoder bitrate and framerate to use from now on.
     */
    decision_t update(const sample_t &sample, std::chrono::steady_clock::time_point now);

    /**
     * @brief Current FEC percentage.
     *
     * @return FEC percentage.
     */
    int fec_percentage() const;

  private:
    /**
     * @brief Encoder bitrate for the current budget and FEC.
     *
     * @return Encoder bitrate in Kbps.
     */
    int encoder_bitrate() const;

    int max_encoder_kbps;  ///< Negotiated encoder bitrate, never exceeded.
    int base_fec;  ///< Configured FEC percentage, the floor for adaptive FEC.
    bool adapt_fec;  ///< False when the configured FEC is too high to budget around.
    double max_budget_kbps;  ///< Total traffic budget at the negotiated bitrate.
    double min_budget_kbps;  ///< Lowest total traffic budget.
    double budget_kbps;  ///< Current total traffic budget.
    int fec;  ///< Current FEC percentage.
    int last_sent_kbps;  ///< Encoder bitrate last reported as changed.
    int max_framerate;  ///< Negotiated framerate.
    int reduced_framerate;  ///< Framerate used while the budget is low.
    int framerate;  ///< Current framerate.

    int rtt_high_steps = 0;  ///< Consecutive intervals with RTT above the baseline margin.
    std::uint32_t rtt_min_current = 0;  ///< Lowest RTT seen in the current baseline window.
    std::uint32_t rtt_min_previous = 0;  ///< Lowest RTT seen in the previous baseline window.
    std::chrono::steady_clock::time_point rtt_window_start {};  ///< Start of the current baseline window.
    std::chrono::steady_clock::time_point last_decrease {};  ///< Time of the last budget decrease.
    std::chrono::steady_clock::time_point last_change {};  ///< Time of the last budget change.
  };
}  // namespace adaptive_stream
