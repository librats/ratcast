// What a share is sent in for the viewers it has: what each can take, the
// layers planned for them, the one each plays, paths held to fewer lines,
// and how fast a viewer's decoder is told to be.

#include "ratcast/client/simulcast.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

PeerId make_peer(uint8_t seed) {
    std::array<uint8_t, 32> key{};
    key.fill(seed);
    return PeerId::from_public_key(key.data(), key.size());
}

constexpr double kWide = 16.0 / 9;
/// A laptop of 3456 x 2160.
constexpr double kLaptop = 1.6;
const std::vector<Codec> kCodecs = {Codec::AV1, Codec::H265, Codec::H264};

StreamDescription layer(StreamId id, Codec codec, uint32_t lines) {
    StreamDescription d;
    d.id = id;
    d.codec = codec;
    d.format = VideoFormat{lines * 16 / 9 / 2 * 2, lines, 60, 1};
    d.lifetime = 200ms;
    d.label = "screen";
    d.simulcast = 1;
    return d;
}

SimulcastViewer viewer(Codec codec, uint32_t lines, std::vector<Codec> decodes = {}) {
    return {{codec, lines}, std::move(decodes)};
}

}  // namespace

// ── What a viewer can take ──────────────────────────────────────────────────

TEST(Simulcast, AScreenIsShownAtTheNearestStep) {
    EXPECT_EQ(lines_for_screen(0), 0u) << "not said";
    EXPECT_EQ(lines_for_screen(720), 720u);
    EXPECT_EQ(lines_for_screen(768), 720u);
    EXPECT_EQ(lines_for_screen(900), 1080u);
    EXPECT_EQ(lines_for_screen(1080), 1080u);
    EXPECT_EQ(lines_for_screen(1200), 1080u);
    EXPECT_EQ(lines_for_screen(1440), 1440u);
    EXPECT_EQ(lines_for_screen(1600), 1440u);
    EXPECT_EQ(lines_for_screen(1800), 2160u);
    EXPECT_EQ(lines_for_screen(2160), 2160u);
    EXPECT_EQ(lines_for_screen(2880), 0u) << "past the largest step: as it comes";
}

TEST(Simulcast, ADecoderTakesTheLinesItKeepsUpWith) {
    EXPECT_EQ(lines_for_decoder(0, 60, kWide), 0u) << "not said";
    // 1080 lines at 60 a second are 124 Mpx/s, 1440 are 221, 2160 are 498.
    EXPECT_EQ(lines_for_decoder(170, 60, kWide), 1080u);
    EXPECT_EQ(lines_for_decoder(300, 60, kWide), 1440u);
    EXPECT_EQ(lines_for_decoder(700, 60, kWide), 2160u);
    EXPECT_EQ(lines_for_decoder(400, 30, kWide), 2160u) << "half the pictures";
    EXPECT_EQ(lines_for_decoder(20, 60, kWide), 720u) << "the least step, however slow";
}

TEST(Simulcast, APathTakesTheLinesItCarries) {
    // At 8 Mbit/s for 1080p60: 720 need 4.4, 1080 8, 1440 12.3.
    EXPECT_EQ(lines_for_path(20'000'000, 60, kWide, 8'000'000), 2160u);
    EXPECT_EQ(lines_for_path(5'000'000, 60, kWide, 8'000'000), 1080u);
    EXPECT_EQ(lines_for_path(3'000'000, 60, kWide, 8'000'000), 720u);
    EXPECT_EQ(lines_for_path(500'000, 60, kWide, 8'000'000), 720u) << "the least step";
}

TEST(Simulcast, ALaptopIsGuessedToDecode1080In60InSoftware) {
    const uint32_t eight = guessed_mpixels(Codec::AV1, 8);
    EXPECT_EQ(lines_for_decoder(eight, 60, kWide), 1080u);
    EXPECT_GT(guessed_mpixels(Codec::H264, 8), eight) << "H.264 decodes faster";
    EXPECT_EQ(guessed_mpixels(Codec::AV1, 0), guessed_mpixels(Codec::AV1, 4)) << "not known";
}

TEST(Simulcast, VasyasLaptopTakesAV1At1080) {
    // The log's: a screen of 1080 lines, dav1d at 300 Mpx/s, a share of
    // 3456 x 2160 — which it was sent in full and decoded in 30 ms.
    const Presence vasya{
        .decodes = {{Codec::AV1, false, 300}, {Codec::H265, false, 300}, {Codec::H264, false, 450}},
        .screen_lines = 1080};
    EXPECT_EQ(reach_of(vasya, kCodecs, 60, kLaptop), (ViewerReach{Codec::AV1, 1080}));
}

TEST(Simulcast, AV1FirstWhereItReachesTheScreen) {
    // A 4K screen: AV1 in software reaches 1440, which is enough (1080 is).
    const Presence desktop{.decodes = {{Codec::AV1, false, 300}, {Codec::H265, true, 0}},
                           .screen_lines = 2160};
    EXPECT_EQ(reach_of(desktop, kCodecs, 60, kWide), (ViewerReach{Codec::AV1, 1440}));
    // A slow computer: AV1 reaches 720 only, its hardware's H.264 the screen.
    const Presence slow{.decodes = {{Codec::AV1, false, 60}, {Codec::H264, true, 0}},
                        .screen_lines = 1080};
    EXPECT_EQ(reach_of(slow, kCodecs, 60, kWide), (ViewerReach{Codec::H264, 1080}));
}

TEST(Simulcast, NoOtherCodecForLinesTheShareIsNeverSentAt) {
    // Four threads, as guessed: AV1 keeps up with 720 lines at 60, H.264 with
    // 1080.
    const Presence slow{.decodes = {{Codec::AV1, false, guessed_mpixels(Codec::AV1, 4)},
                                    {Codec::H264, false, guessed_mpixels(Codec::H264, 4)}},
                        .screen_lines = 2160};
    EXPECT_EQ(reach_of(slow, kCodecs, 60, kWide), (ViewerReach{Codec::H264, 1080}));
    // A share sent at 720 lines at most, as asked or as its pictures have:
    // AV1 is enough.
    EXPECT_EQ(reach_of(slow, kCodecs, 60, kWide, 720), (ViewerReach{Codec::AV1, 720}));
    // At 1080, AV1 would not keep up: H.264 still.
    EXPECT_EQ(reach_of(slow, kCodecs, 60, kWide, 1080), (ViewerReach{Codec::H264, 1080}));
    // What it can take is what it can, whatever the share is sent at.
    const Presence fast{.decodes = {{Codec::AV1, false, guessed_mpixels(Codec::AV1, 16)}},
                        .screen_lines = 2160};
    EXPECT_EQ(reach_of(fast, kCodecs, 60, kWide, 720), (ViewerReach{Codec::AV1, 1440}));
}

TEST(Simulcast, AShareHeldTo720IsOneLayerForAWeakAndAStrongComputer) {
    const auto guessed = [](unsigned threads) {
        return Presence{.decodes = {{Codec::AV1, false, guessed_mpixels(Codec::AV1, threads)},
                                    {Codec::H264, false, guessed_mpixels(Codec::H264, threads)}},
                        .screen_lines = 2160};
    };
    std::vector<SimulcastViewer> viewers;
    for (const unsigned threads : {4u, 8u}) {
        viewers.push_back(
            {reach_of(guessed(threads), kCodecs, 60, kWide, 720), {Codec::AV1, Codec::H264}});
    }
    const SimulcastPlan plan = plan_layers(viewers, 3, 720, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 720}}));
}

TEST(Simulcast, APhoneTakesWhatItsHardwareDecodes) {
    const Presence phone{.decodes = {{Codec::H265, true, 0}, {Codec::H264, true, 0}},
                         .screen_lines = 1080};
    EXPECT_EQ(reach_of(phone, kCodecs, 60, kWide), (ViewerReach{Codec::H265, 1080}));
    const std::vector<Codec> no_hevc_encoder = {Codec::AV1, Codec::H264};
    EXPECT_EQ(reach_of(phone, no_hevc_encoder, 60, kWide), (ViewerReach{Codec::H264, 1080}));
}

TEST(Simulcast, AViewerThatSaysNothingIsHeldToNothing) {
    EXPECT_EQ(reach_of(Presence{}, kCodecs, 60, kWide), (ViewerReach{Codec::AV1, 0}));
    EXPECT_EQ(reach_of(Presence{.screen_lines = 1440}, kCodecs, 60, kWide),
              (ViewerReach{Codec::AV1, 1440}));
    // A tool that decodes as fast as it can.
    EXPECT_EQ(reach_of(Presence{.decodes = {{Codec::AV1}}}, kCodecs, 60, kWide),
              (ViewerReach{Codec::AV1, 0}));
}

TEST(Simulcast, AViewerThatDecodesNoneOfTheCodecsGetsTheFirst) {
    const Presence other{.decodes = {{static_cast<Codec>(9)}}, .screen_lines = 1080};
    EXPECT_EQ(reach_of(other, kCodecs, 60, kWide), (ViewerReach{Codec::AV1, 1080}));
}

// ── The layers planned ──────────────────────────────────────────────────────

TEST(Simulcast, WithNobodyOneLayerAsAsked) {
    const SimulcastPlan plan = plan_layers({}, 3, 1080, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 1080}}));
    EXPECT_TRUE(plan.layer_of.empty());
    EXPECT_EQ(plan_layers({}, 3, 0, 2160, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}}));
}

TEST(Simulcast, OneViewerGetsWhatItTakes) {
    const std::vector viewers = {viewer(Codec::AV1, 1080)};
    const SimulcastPlan plan = plan_layers(viewers, 3, 0, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 1080}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0}));
}

TEST(Simulcast, NoLayerHasMoreThanAskedOrThanThePicturesHave) {
    const std::vector viewers = {viewer(Codec::AV1, 0), viewer(Codec::AV1, 1440)};
    // Asked for 1080: both at it.
    EXPECT_EQ(plan_layers(viewers, 3, 1080, 2160, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::AV1, 1080}}));
    // A window of 1200 lines: 1440 is as it comes.
    EXPECT_EQ(plan_layers(viewers, 3, 0, 1200, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}}));
    // And of 600, sent at no more than asked, all one.
    EXPECT_EQ(plan_layers(viewers, 3, 1080, 600, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::AV1, 1080}}));
    // Not known: as they say.
    EXPECT_EQ(plan_layers(viewers, 3, 0, 0, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::AV1, 1440}}));
}

TEST(Simulcast, ViewersApartGetLayersApart) {
    const std::vector viewers = {viewer(Codec::AV1, 1080), viewer(Codec::AV1, 0),
                                 viewer(Codec::AV1, 1080)};
    const SimulcastPlan plan = plan_layers(viewers, 3, 0, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::AV1, 1080}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{1, 0, 1}));
}

TEST(Simulcast, WithOneLayerEveryoneGetsWhatTheLeastTakes) {
    const std::vector viewers = {viewer(Codec::AV1, 0), viewer(Codec::AV1, 1080),
                                 viewer(Codec::AV1, 1440)};
    const SimulcastPlan plan = plan_layers(viewers, 1, 0, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 1080}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 0, 0}));
}

TEST(Simulcast, MergesWhatLosesTheFewestSteps) {
    // Two at 4K, one at 1440, one at 720; two layers: the one at 1440 goes
    // down a step, not the two at 4K two steps.
    const std::vector viewers = {viewer(Codec::AV1, 0), viewer(Codec::AV1, 0),
                                 viewer(Codec::AV1, 1440), viewer(Codec::AV1, 720)};
    const SimulcastPlan plan = plan_layers(viewers, 2, 0, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::AV1, 720}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 0, 1, 1}));
}

TEST(Simulcast, APhoneGetsALayerOfItsOwnCodec) {
    const std::vector viewers = {
        viewer(Codec::AV1, 0, {Codec::AV1, Codec::H265, Codec::H264}),
        viewer(Codec::H265, 1080, {Codec::H265, Codec::H264}),
    };
    const SimulcastPlan plan = plan_layers(viewers, 3, 0, 2160, Codec::AV1);
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::H265, 1080}}));
    // One layer: in what both decode, at the lines of the least.
    EXPECT_EQ(plan_layers(viewers, 1, 0, 2160, Codec::AV1).layers,
              (std::vector<LayerPlan>{{Codec::H265, 1080}}));
}

TEST(Simulcast, LayersOfCodecsNobodyElseDecodesAreLeftToTheMostLinesTheyTake) {
    // Each decodes its own alone: one goes, its viewer to the layer of the
    // most lines it takes that it decodes, or the fewest it decodes, or any.
    const std::vector viewers = {
        viewer(Codec::AV1, 0, {Codec::AV1}),
        viewer(Codec::H265, 1080, {Codec::H265}),
        viewer(Codec::H264, 720, {Codec::H264}),
    };
    const SimulcastPlan plan = plan_layers(viewers, 2, 0, 2160, Codec::AV1);
    ASSERT_EQ(plan.layers.size(), 2u);
    for (size_t i = 0; i < viewers.size(); ++i) EXPECT_LT(plan.layer_of[i], 2u);
}

// ── What the sender's encoders allow ────────────────────────────────────────

namespace {

/// A viewer that takes `codec` at `lines`, and `otherwise` where that is
/// not to be had.
SimulcastViewer viewer_or(Codec codec, uint32_t lines, ViewerReach otherwise) {
    return {{codec, lines}, kCodecs, otherwise};
}

}  // namespace

TEST(Simulcast, ACodecCodedInSoftwareGoesInOneLayerTheRestInWhatTheGpuCodes) {
    // AV1 is the CPU's here: the largest layer in it, the weaker viewers in
    // H.265 and H.264, which the GPU codes.
    const std::vector viewers = {
        viewer_or(Codec::AV1, 0, {Codec::H265, 0}),
        viewer_or(Codec::AV1, 1080, {Codec::H265, 1080}),
        viewer_or(Codec::AV1, 720, {Codec::H264, 720}),
    };
    const SimulcastPlan plan =
        plan_layers(viewers, 3, 0, 2160, Codec::AV1, {.software = {Codec::AV1}});
    EXPECT_EQ(plan.layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::H265, 1080}, {Codec::H264, 720}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 1, 2}));
    EXPECT_EQ(plan.moved, (std::vector<bool>{false, true, true}));

    // As before where it is the GPU's.
    const SimulcastPlan before = plan_layers(viewers, 3, 0, 2160, Codec::AV1);
    EXPECT_EQ(before.layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::AV1, 1080}, {Codec::AV1, 720}}));
    EXPECT_EQ(before.moved, (std::vector<bool>{false, false, false}));
}

TEST(Simulcast, ViewersMovedOffSoftwareShareWhatTheyTakeOtherwise) {
    const std::vector viewers = {
        viewer_or(Codec::AV1, 0, {Codec::H265, 0}),
        viewer_or(Codec::AV1, 1080, {Codec::H265, 1080}),
        viewer_or(Codec::AV1, 1440, {Codec::H265, 1080}),
    };
    const SimulcastPlan plan =
        plan_layers(viewers, 3, 0, 2160, Codec::AV1, {.software = {Codec::AV1}});
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::H265, 1080}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 1, 1}));
}

TEST(Simulcast, AViewerOfNothingElseGoesOnALayerThereIs) {
    // It decodes AV1 alone: on the one layer in it, more lines than it takes
    // — as one stream for everyone would be — not a second encoder in
    // software.
    const std::vector viewers = {
        viewer(Codec::AV1, 0, {Codec::AV1}),
        viewer(Codec::AV1, 720, {Codec::AV1}),
    };
    const SimulcastPlan plan =
        plan_layers(viewers, 3, 0, 2160, Codec::AV1, {.software = {Codec::AV1}});
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 0}));
    EXPECT_EQ(plan.moved, (std::vector<bool>{false, true}));

    // Beside a layer in a codec it does not decode, still on its own codec's.
    const std::vector three = {
        viewer(Codec::AV1, 0, {Codec::AV1}),
        viewer_or(Codec::AV1, 720, {Codec::H264, 720}),
        viewer(Codec::AV1, 720, {Codec::AV1}),
    };
    const SimulcastPlan beside =
        plan_layers(three, 3, 0, 2160, Codec::AV1, {.software = {Codec::AV1}});
    EXPECT_EQ(beside.layers, (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::H264, 720}}));
    EXPECT_EQ(beside.layer_of, (std::vector<size_t>{0, 1, 0}));
}

TEST(Simulcast, AsManyLayersInSoftwareAsAllowed) {
    const std::vector viewers = {
        viewer_or(Codec::AV1, 0, {Codec::H265, 0}),
        viewer_or(Codec::AV1, 1080, {Codec::H265, 1080}),
        viewer_or(Codec::AV1, 720, {Codec::H264, 720}),
    };
    const SimulcastPlan plan = plan_layers(viewers, 3, 0, 2160, Codec::AV1,
                                           {.software = {Codec::AV1}, .most_software = 2});
    EXPECT_EQ(plan.layers,
              (std::vector<LayerPlan>{{Codec::AV1, 0}, {Codec::AV1, 1080}, {Codec::H264, 720}}));
}

TEST(Simulcast, OneLayerOfTheEncodersIsWhatEveryViewerTakes) {
    // Every codec the CPU's: one layer, which a weak viewer takes too — not
    // the largest kept, which it cannot decode.
    const std::vector viewers = {
        viewer(Codec::AV1, 0, {Codec::AV1}),
        viewer(Codec::AV1, 720, {Codec::AV1}),
    };
    const SimulcastPlan plan =
        plan_layers(viewers, 1, 0, 2160, Codec::AV1, {.software = {Codec::AV1}});
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::AV1, 720}}));
    EXPECT_EQ(plan.layer_of, (std::vector<size_t>{0, 0}));
    EXPECT_EQ(plan.moved, (std::vector<bool>{false, false}));

    // A codec not tried yet alike: one layer is one of it at most.
    const std::vector apart = {
        viewer(Codec::H265, 1080, {Codec::H265, Codec::H264}),
        viewer(Codec::H264, 720, {Codec::H264}),
    };
    EXPECT_EQ(
        plan_layers(apart, 1, 0, 2160, Codec::H265, {.untried = {Codec::H265, Codec::H264}}).layers,
        (std::vector<LayerPlan>{{Codec::H264, 720}}));
}

TEST(Simulcast, OneLayerOfTheEncodersIsForTheLargestScreenAndTheSlowestDecoder) {
    const Presence laptop{.decodes = {{Codec::AV1, true, 0}}, .screen_lines = 768};
    const Presence desktop{.decodes = {{Codec::AV1, true, 0}}, .screen_lines = 1440};
    const Presence tool{.decodes = {{Codec::AV1}}};
    EXPECT_EQ(screen_for_all(std::vector<std::optional<Presence>>{laptop, desktop}), 1440u);
    EXPECT_EQ(screen_for_all(std::vector<std::optional<Presence>>{laptop, tool}), 0u)
        << "a screen not said: as the pictures come";
    EXPECT_EQ(screen_for_all(std::vector<std::optional<Presence>>{laptop, std::nullopt}), 0u)
        << "a viewer not known alike";
    EXPECT_EQ(screen_for_all(std::vector<std::optional<Presence>>{}), 0u);

    // What the publisher plans in one layer of the encoders: each viewer as
    // if its screen were the largest of them.
    const auto one_layer = [](std::vector<std::optional<Presence>> presences) {
        const uint32_t screen = screen_for_all(presences);
        std::vector<SimulcastViewer> viewers;
        for (std::optional<Presence>& presence : presences) {
            presence->screen_lines = screen;
            viewers.push_back(
                viewer(Codec::AV1, reach_of(*presence, kCodecs, 60, kWide).lines, {Codec::AV1}));
        }
        return plan_layers(viewers, 1, 0, 2160, Codec::AV1, {.software = {Codec::AV1}}).layers;
    };
    // The small screen holds the large one to nothing.
    EXPECT_EQ(one_layer({laptop, desktop}), (std::vector<LayerPlan>{{Codec::AV1, 1440}}));
    // A decoder that keeps up with 720 lines does: it would fall behind.
    const Presence slow{.decodes = {{Codec::AV1, false, guessed_mpixels(Codec::AV1, 4)}},
                        .screen_lines = 2160};
    EXPECT_EQ(one_layer({laptop, desktop, slow}), (std::vector<LayerPlan>{{Codec::AV1, 720}}));
}

TEST(Simulcast, ACodecNotTriedYetGoesInOneLayerFirst) {
    // H.265 has not been coded in here: one layer to find out what codes it.
    const std::vector viewers = {
        viewer_or(Codec::H265, 1080, {Codec::H265, 1080}),
        viewer_or(Codec::H265, 720, {Codec::H264, 720}),
    };
    const SimulcastPlan plan =
        plan_layers(viewers, 3, 0, 2160, Codec::H265, {.untried = {Codec::H265, Codec::H264}});
    EXPECT_EQ(plan.layers, (std::vector<LayerPlan>{{Codec::H265, 1080}, {Codec::H264, 720}}));
    EXPECT_EQ(plan.moved, (std::vector<bool>{false, true}));
}

// ── The layer a viewer plays ────────────────────────────────────────────────

TEST(Simulcast, AViewerPlaysTheMostLinesItTakes) {
    const std::vector layers = {layer(1, Codec::AV1, 2160), layer(257, Codec::AV1, 1080),
                                layer(513, Codec::AV1, 720)};
    const Presence any;
    EXPECT_EQ(choose_layer({Codec::AV1, 0}, any, layers), 0u);
    EXPECT_EQ(choose_layer({Codec::AV1, 1440}, any, layers), 1u);
    EXPECT_EQ(choose_layer({Codec::AV1, 1080}, any, layers), 1u);
    EXPECT_EQ(choose_layer({Codec::AV1, 720}, any, layers), 2u);
    // A window's 1124 lines are 1080's, as near as makes no matter.
    const std::vector window = {layer(1, Codec::AV1, 1124), layer(257, Codec::AV1, 720)};
    EXPECT_EQ(choose_layer({Codec::AV1, 1080}, any, window), 0u);
}

TEST(Simulcast, AViewerPlaysOnlyWhatItDecodes) {
    const std::vector layers = {layer(1, Codec::AV1, 2160), layer(257, Codec::H264, 1080)};
    const Presence phone{.decodes = {{Codec::H265, true}, {Codec::H264, true}}};
    EXPECT_EQ(choose_layer({Codec::H265, 0}, phone, layers), 1u);
    const Presence old{.decodes = {{Codec::H265, true}}};
    EXPECT_EQ(choose_layer({Codec::H265, 0}, old, layers), std::nullopt);
}

TEST(Simulcast, AViewerTakingFewerLinesThanAnyPlaysTheFewest) {
    const std::vector layers = {layer(1, Codec::AV1, 2160), layer(257, Codec::AV1, 1440)};
    EXPECT_EQ(choose_layer({Codec::AV1, 720}, Presence{}, layers), 1u);
}

TEST(Simulcast, AmongLayersAlikeItsOwnCodecFirst) {
    const std::vector layers = {layer(1, Codec::AV1, 1080), layer(257, Codec::H265, 1080)};
    EXPECT_EQ(choose_layer({Codec::H265, 1080}, Presence{}, layers), 1u);
    EXPECT_EQ(choose_layer({Codec::AV1, 1080}, Presence{}, layers), 0u);
}

// ── Paths held to fewer lines ───────────────────────────────────────────────

TEST(PathCeilings, APathIsNarrowBesideOthersThatCarryTwiceAsMuch) {
    using Others = std::vector<std::optional<uint64_t>>;
    // A 4K layer needs 22 Mbit/s.
    EXPECT_TRUE(PathCeilings::narrow(3'000'000, 22'000'000, Others{std::nullopt}));
    EXPECT_TRUE(PathCeilings::narrow(3'000'000, 22'000'000, Others{30'000'000}));
    EXPECT_FALSE(PathCeilings::narrow(3'000'000, 22'000'000, Others{4'000'000}))
        << "the others no wider: the sender's uplink, or all alike";
    EXPECT_FALSE(PathCeilings::narrow(12'000'000, 22'000'000, Others{std::nullopt}))
        << "carries half or more";
    EXPECT_FALSE(PathCeilings::narrow(3'000'000, 22'000'000, Others{})) << "alone";
}

TEST(PathCeilings, AViewerIsHeldToWhatItsPathTakesOfTheLinesPlanned) {
    using Others = std::vector<std::optional<uint64_t>>;
    // A 4K layer needs 22.6 Mbit/s; 3 Mbit/s takes 720 lines (4.4 at 60%).
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{30'000'000}, 2160, 60, kWide, 8'000'000),
              720u);
    // Judged at the lines planned, whatever its rate control brought the
    // layer down to: the narrow path pulled it there, and holds it there
    // for all unless held apart.
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{std::nullopt}, 1080, 60, kWide, 8'000'000),
              720u);
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{30'000'000}, 720, 60, kWide, 8'000'000), 0u)
        << "it takes what is planned";
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{}, 2160, 60, kWide, 8'000'000), 0u)
        << "alone";
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{4'000'000}, 2160, 60, kWide, 8'000'000), 0u)
        << "the others no wider";
    EXPECT_EQ(PathCeilings::ceiling(3'000'000, Others{30'000'000}, 0, 60, kWide, 8'000'000), 0u)
        << "the pictures' lines not known";
}

TEST(PathCeilings, AViewerIsHeldForAMinuteThenLongerEachTimeItComesBackNarrow) {
    PathCeilings ceilings;
    const PeerId vasya = make_peer(1);
    const Timestamp start{100s};
    EXPECT_EQ(ceilings.lines(vasya, start), 0u);
    ceilings.hold(vasya, 1080, start);
    EXPECT_EQ(ceilings.lines(vasya, start + 59s), 1080u);
    EXPECT_EQ(ceilings.lines(vasya, start + 60s), 0u) << "let go, tried again";
    // Narrow again soon after: twice as long.
    ceilings.hold(vasya, 1080, start + 70s);
    EXPECT_EQ(ceilings.until(vasya), start + 70s + 2min);
    ceilings.hold(vasya, 720, start + 80s);  // held still: the fewer lines kept
    EXPECT_EQ(ceilings.lines(vasya, start + 80s), 720u);
    EXPECT_EQ(ceilings.until(vasya), start + 70s + 2min) << "for no longer";
    // Long after: a minute again.
    ceilings.hold(vasya, 1080, start + 70s + 2min + 10min);
    EXPECT_EQ(ceilings.until(vasya), start + 70s + 2min + 11min);
}

TEST(PathCeilings, AViewerIsHeldSixteenMinutesAtMost) {
    PathCeilings ceilings;
    const PeerId vasya = make_peer(1);
    Timestamp now{100s};
    for (int i = 0; i < 8; ++i) {
        ceilings.hold(vasya, 720, now);
        now = *ceilings.until(vasya) + 10s;
    }
    ceilings.hold(vasya, 720, now);
    EXPECT_EQ(*ceilings.until(vasya) - now, 16min);
    ceilings.forget(vasya);
    EXPECT_EQ(ceilings.until(vasya), std::nullopt);
}

// ── How fast a decoder is told to be ────────────────────────────────────────

namespace {

/// Five seconds of `width` x `height` pictures, `rate` a second, each taking
/// `each` to decode and nine in ten no more than `slow`.
DecoderSpeed::Look look_at(double rate, Duration each, Duration slow, bool fell_behind = false,
                           uint32_t width = 1920, uint32_t height = 1080) {
    const auto pictures = uint64_t(rate * 5);
    return {.width = width,
            .height = height,
            .over = 5s,
            .pictures = pictures,
            .decoding = each * int64_t(pictures),
            .slow = slow,
            .fell_behind = fell_behind};
}

}  // namespace

TEST(DecoderSpeed, AFastDecoderIsToldFasterTwiceAtMostAndNoMoreOftenThanEveryTenSeconds) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    // 1080 lines in 3 ms: 691 Mpx/s.
    const DecoderSpeed::Look fast = look_at(60, 2ms, 3ms);
    EXPECT_EQ(speed.look(fast, 240, start), 480u) << "twice what was said at most";
    EXPECT_EQ(speed.look(fast, 480, start + 5s), std::nullopt) << "told a moment ago";
    EXPECT_EQ(speed.look(fast, 480, start + 10s), 691u);
    EXPECT_EQ(speed.look(fast, 691, start + 20s), std::nullopt) << "nothing new";
}

TEST(DecoderSpeed, PicturesThatHardlyMoveSayNothingOfItsSpeed) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    EXPECT_EQ(speed.look(look_at(5, 1ms, 1ms), 240, start), std::nullopt) << "too few";
    EXPECT_EQ(speed.look(look_at(15, 1ms, 1ms), 240, start), std::nullopt)
        << "enough, but too few a second to judge it faster by";
    EXPECT_EQ(speed.look(look_at(60, 1ms, 0ms), 240, start), std::nullopt) << "not timed yet";
}

TEST(DecoderSpeed, SlowerIsToldOnlyWhereItDecodesNearWhatItIsFoundToManage) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    // Small pictures keep its threads idle: 640 x 360 in 5 ms says 46 Mpx/s
    // of a decoder that decodes 7 a second of them.
    EXPECT_EQ(speed.look(look_at(30, 3ms, 5ms, false, 640, 360), 240, start), std::nullopt);
    // 1080 lines at 60 in 20 ms or less: 103 Mpx/s, and 124 decoded.
    EXPECT_EQ(speed.look(look_at(60, 12ms, 20ms), 240, start), 103u);
}

TEST(DecoderSpeed, ADecoderThatFallsBehindIsToldAtOnceWhatItManagesAndHeldToIt) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    // A still screen said it fast…
    ASSERT_EQ(speed.look(look_at(60, 1ms, 1ms), 480, start), 960u);
    // …then the pictures moved: 8 a second shown, 100 ms each, its frames
    // overflowing — told at once, however lately it was told before, and
    // however few pictures there were to time.
    const std::optional<uint32_t> managed =
        speed.look(look_at(8, 100ms, 0ms, true), 960, start + 5s);
    EXPECT_EQ(managed, 20u) << "2 Mpx in 100 ms";
    EXPECT_EQ(speed.ceiling(start + 5s), 20u);
    // Fast again on still pictures: held to what it managed for a minute…
    const DecoderSpeed::Look still = look_at(60, 1ms, 3ms);
    EXPECT_EQ(speed.look(still, 20, start + 20s), std::nullopt);
    EXPECT_EQ(speed.look(still, 20, start + 64s), std::nullopt);
    // …then let go: twice at a time again.
    EXPECT_EQ(speed.ceiling(start + 65s), 0u);
    EXPECT_EQ(speed.look(still, 20, start + 65s), 40u);
}

TEST(DecoderSpeed, ABurstAfterTheNetworkHeldFramesUpIsNoFallingBehind) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    // Its frames overflowed, but it was at work a tenth of the time.
    EXPECT_EQ(speed.look(look_at(60, 1600us, 2ms, true), 960, start), std::nullopt);
    EXPECT_EQ(speed.ceiling(start), 0u);
}

TEST(DecoderSpeed, AtWorkAllTheTimeIsBehindWhateverItsFramesDid) {
    DecoderSpeed speed;
    // 30 a second, 31.6 ms each: 95% of the time, 66 Mpx/s.
    EXPECT_EQ(speed.look(look_at(30, 31600us, 33ms), 240, Timestamp{100s}), 65u);
    EXPECT_EQ(speed.ceiling(Timestamp{100s}), 65u);
}

TEST(DecoderSpeed, ADecoderIsHeldLongerEachTimeItFallsBehindAgain) {
    DecoderSpeed speed;
    const Timestamp start{100s};
    const DecoderSpeed::Look behind = look_at(8, 100ms, 0ms, true);
    (void)speed.look(behind, 960, start);
    EXPECT_NE(speed.ceiling(start + 59s), 0u);
    EXPECT_EQ(speed.ceiling(start + 60s), 0u);
    // Behind again soon after being let go: two minutes.
    (void)speed.look(behind, 40, start + 70s);
    EXPECT_NE(speed.ceiling(start + 70s + 119s), 0u);
    EXPECT_EQ(speed.ceiling(start + 70s + 120s), 0u);
    // Long after: a minute again.
    (void)speed.look(behind, 40, start + 70s + 120s + 10min);
    EXPECT_EQ(speed.ceiling(start + 70s + 120s + 10min + 60s), 0u);
}
