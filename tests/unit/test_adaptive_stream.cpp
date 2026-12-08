/**
 * @file tests/unit/test_adaptive_stream.cpp
 * @brief Tests for the network-adaptive bitrate, FEC and framerate controller.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <chrono>

// local includes
#include <src/adaptive_stream.h>

using namespace std::literals;

namespace {
  const auto t0 = std::chrono::steady_clock::time_point {} + 100s;

  adaptive_stream::sample_t clean(std::uint32_t rtt_ms) {
    return {rtt_ms, 100, 0, 0};
  }

  /**
   * @brief Baseline RTT of 10 ms, then two high-RTT intervals: the first budget cut (to 16000 Kbps) happens at t0 + 1 s.
   */
  void congest_once(adaptive_stream::controller_t &controller) {
    controller.update(clean(10), t0);
    controller.update(clean(100), t0 + 500ms);
    controller.update(clean(100), t0 + 1000ms);
  }
}  // namespace

TEST(AdaptiveStreamTests, StableNetworkKeepsNegotiatedSettings) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  for (int i = 0; i < 20; ++i) {
    const auto decision = controller.update(clean(10), t0 + i * 500ms);
    EXPECT_EQ(decision.encoder_bitrate_kbps, 16000);
    EXPECT_EQ(decision.fec_percentage, 20);
    EXPECT_EQ(decision.framerate, 60);
    EXPECT_FALSE(decision.rate_changed);
  }
}

TEST(AdaptiveStreamTests, SustainedRttRiseLowersBitrate) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);

  EXPECT_FALSE(controller.update(clean(100), t0 + 500ms).rate_changed);  // one high interval is not enough
  const auto decision = controller.update(clean(100), t0 + 1000ms);

  EXPECT_TRUE(decision.rate_changed);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 12800);
}

TEST(AdaptiveStreamTests, SingleRttSpikeIsIgnored) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);
  controller.update(clean(300), t0 + 500ms);

  const auto decision = controller.update(clean(10), t0 + 1000ms);

  EXPECT_FALSE(decision.rate_changed);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 16000);
}

TEST(AdaptiveStreamTests, RttJitterWithinMarginIsNotCongestion) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);

  controller.update(clean(45), t0 + 500ms);
  const auto decision = controller.update(clean(45), t0 + 1000ms);

  EXPECT_FALSE(decision.rate_changed);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 16000);
}

TEST(AdaptiveStreamTests, DecreasesAtMostOncePerSecond) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  congest_once(controller);

  EXPECT_EQ(controller.update(clean(100), t0 + 1500ms).encoder_bitrate_kbps, 12800);
  EXPECT_EQ(controller.update(clean(100), t0 + 2000ms).encoder_bitrate_kbps, 10240);
}

TEST(AdaptiveStreamTests, RecoversUpToNegotiatedBitrate) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  congest_once(controller);

  EXPECT_EQ(controller.update(clean(10), t0 + 2500ms).encoder_bitrate_kbps, 12800);
  EXPECT_EQ(controller.update(clean(10), t0 + 3000ms).encoder_bitrate_kbps, 14080);

  int bitrate = 0;
  for (int i = 0; i < 20; ++i) {
    bitrate = controller.update(clean(10), t0 + 5s + i * 2s).encoder_bitrate_kbps;
  }
  EXPECT_EQ(bitrate, 16000);
}

TEST(AdaptiveStreamTests, BitrateNeverDropsBelowFloor) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);

  // Stay inside the first two RTT windows: after that a lasting RTT becomes the new baseline.
  int bitrate = 0;
  for (int i = 1; i <= 15; ++i) {
    bitrate = controller.update(clean(100), t0 + i * 1s).encoder_bitrate_kbps;
  }
  EXPECT_EQ(bitrate, 1600);  // 2000 Kbps budget with 20% FEC
}

TEST(AdaptiveStreamTests, LastingRttBecomesNewBaseline) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);

  int lowest = 0;
  for (int i = 1; i <= 19; ++i) {
    lowest = controller.update(clean(100), t0 + i * 1s).encoder_bitrate_kbps;
  }
  int later = 0;
  for (int i = 20; i <= 30; ++i) {
    later = controller.update(clean(100), t0 + i * 1s).encoder_bitrate_kbps;
  }

  EXPECT_GT(later, lowest);  // stable at the new RTT, so the budget grows again
}

TEST(AdaptiveStreamTests, PacketLossRaisesFecAndKeepsTotalTraffic) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  const auto decision = controller.update({10, 100, 2, 0}, t0);

  EXPECT_EQ(decision.fec_percentage, 26);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 14800);
  EXPECT_TRUE(decision.rate_changed);
}

TEST(AdaptiveStreamTests, ModerateLossIsLeftToFec) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  const auto decision = controller.update({10, 100, 5, 2}, t0);

  EXPECT_EQ(decision.fec_percentage, 35);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 13000);  // full 20000 Kbps budget, 65% for video
}

TEST(AdaptiveStreamTests, FecFallsBackWhenLossStops) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update({10, 100, 2, 0}, t0);

  EXPECT_EQ(controller.update(clean(10), t0 + 500ms).fec_percentage, 24);
  EXPECT_EQ(controller.update(clean(10), t0 + 1000ms).fec_percentage, 22);
  const auto decision = controller.update(clean(10), t0 + 1500ms);
  EXPECT_EQ(decision.fec_percentage, 20);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 16000);
  EXPECT_TRUE(decision.rate_changed);
}

TEST(AdaptiveStreamTests, LostFrameRaisesFecByTenPoints) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  EXPECT_EQ(controller.update({10, 100, 1, 1}, t0).fec_percentage, 30);
}

TEST(AdaptiveStreamTests, FecIsCappedAtFiftyPercent) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  EXPECT_EQ(controller.update({10, 100, 40, 3}, t0).fec_percentage, 50);
}

TEST(AdaptiveStreamTests, VeryHeavyLossIsTreatedAsCongestion) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  const auto decision = controller.update({10, 100, 15, 0}, t0);

  EXPECT_EQ(decision.fec_percentage, 50);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 8000);  // 16000 Kbps budget, 50% for video
}

TEST(AdaptiveStreamTests, HighConfiguredFecStaysFixed) {
  adaptive_stream::controller_t controller {10000, 90, 60};
  controller.update(clean(10), t0);
  controller.update({100, 100, 10, 2}, t0 + 500ms);

  const auto decision = controller.update({100, 100, 10, 2}, t0 + 1000ms);

  EXPECT_EQ(decision.fec_percentage, 90);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 8000);
}

TEST(AdaptiveStreamTests, NoTrafficMeansNoLoss) {
  adaptive_stream::controller_t controller {16000, 20, 60};

  const auto decision = controller.update({0, 0, 3, 0}, t0);

  EXPECT_EQ(decision.fec_percentage, 20);
  EXPECT_EQ(decision.encoder_bitrate_kbps, 16000);
  EXPECT_EQ(controller.fec_percentage(), 20);
}

TEST(AdaptiveStreamTests, LowBudgetHalvesFramerate) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);

  adaptive_stream::decision_t decision {};
  for (int i = 1; i <= 6; ++i) {
    decision = controller.update(clean(100), t0 + i * 1s);
    if (i < 6) {
      EXPECT_EQ(decision.framerate, 60);  // budget still above 40%
    }
  }

  EXPECT_EQ(decision.framerate, 30);  // 20000 * 0.8^5 = 6554 Kbps, below 40% of 20000
  EXPECT_TRUE(decision.rate_changed);
}

TEST(AdaptiveStreamTests, FramerateComesBackAboveSixtyPercent) {
  adaptive_stream::controller_t controller {16000, 20, 60};
  controller.update(clean(10), t0);
  for (int i = 1; i <= 6; ++i) {
    controller.update(clean(100), t0 + i * 1s);
  }

  int framerate = 0;
  int budget_steps = 0;
  for (auto t = t0 + 8s; framerate != 60 && budget_steps < 20; t += 2s, ++budget_steps) {
    framerate = controller.update(clean(10), t).framerate;
  }

  EXPECT_EQ(framerate, 60);
  EXPECT_EQ(budget_steps, 7);  // 6554 * 1.1^n >= 12000 (60% of 20000) needs n = 7 increases
}

TEST(AdaptiveStreamTests, LowFramerateStreamsAreNotHalved) {
  adaptive_stream::controller_t controller {16000, 20, 30};
  controller.update(clean(10), t0);

  adaptive_stream::decision_t decision {};
  for (int i = 1; i <= 15; ++i) {
    decision = controller.update(clean(100), t0 + i * 1s);
  }

  EXPECT_EQ(decision.framerate, 30);
}
