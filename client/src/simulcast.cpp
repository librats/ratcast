#include "ratcast/client/simulcast.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "ratcast/client/size_adapter.h"

namespace ratcast {
namespace {

using namespace std::chrono_literals;

/// What a viewer's codec must reach before another is taken in its place:
/// as many lines as its screen shows, no more than this.
constexpr uint32_t kEnoughLines = 1080;
/// Of what a size needs, what a path must carry for it: as SizeAdapter goes up.
constexpr double kPathTakes = 0.6;
/// A layer of up to this much more than a viewer takes is still one it takes:
/// sizes that are no step (a window's).
constexpr double kSlack = 1.1;
/// How long a viewer is held to fewer lines for its path, at first and at
/// most, and how soon after being let go its path found narrow again counts
/// as the try failing.
constexpr Duration kHeldFirst = 1min;
constexpr Duration kHeldMost = 16min;
constexpr Duration kFailedWithin = 2min;

/// What a decoder's speed must move by to be told: a quarter. And how often
/// it may be told at most but where it falls behind: each told changes what
/// senders plan.
constexpr double kSpeedNews = 0.25;
constexpr Duration kSpeedToldEvery = 10s;
/// Pictures handed on over a look for the time they took to say anything of
/// the decoder, and how many a second for it to be judged faster: pictures
/// that move.
constexpr uint64_t kMeasuredPictures = 60;
constexpr double kMovingRate = 20;
/// Of the time looked at, how much a decoder whose frames overflowed was at
/// work for it to have fallen behind — not a burst of them after the network
/// held them up, which a fast one decodes in a moment — and how much is
/// behind whatever its frames did.
constexpr double kBusyBehind = 0.5;
constexpr double kBusyAll = 0.9;

/// The least step.
constexpr uint32_t kLeast = SizeAdapter::kLevels[std::size(SizeAdapter::kLevels) - 1];

/// How far down the steps `lines` is: 0 as they come, 1 for the largest step.
int rank(uint32_t lines) noexcept {
    if (lines == 0) return 0;
    return 1 + int(std::ranges::count_if(SizeAdapter::kLevels,
                                         [&](uint32_t level) { return level > lines; }));
}

}  // namespace

uint32_t lines_for_screen(uint32_t screen_lines) noexcept {
    if (screen_lines == 0 || screen_lines > SizeAdapter::kLevels[0]) return 0;
    uint32_t best = 0;
    double best_by = 0;
    for (const uint32_t level : SizeAdapter::kLevels) {  // the larger first: it wins a tie
        const double by = std::abs(std::log(double(level) / screen_lines));
        if (best == 0 || by < best_by) {
            best = level;
            best_by = by;
        }
    }
    return best;
}

uint32_t lines_for_decoder(uint32_t mpixels, uint32_t frame_rate, double aspect) noexcept {
    if (mpixels == 0) return 0;
    const double budget = mpixels * 1e6 * kDecodeRoom;
    const double rate = std::max(frame_rate, 1u);
    for (const uint32_t level : SizeAdapter::kLevels) {
        if (double(level) * level * aspect * rate <= budget) return level;
    }
    return kLeast;
}

uint32_t lines_for_path(uint64_t bits_per_second, uint32_t frame_rate, double aspect,
                        uint32_t at_1080p60) noexcept {
    for (const uint32_t level : SizeAdapter::kLevels) {
        const uint32_t needs = bitrate_for_size(uint32_t(level * aspect) / 2 * 2, level,
                                                std::max(frame_rate, 1u), at_1080p60);
        if (needs * kPathTakes <= double(bits_per_second)) return level;
    }
    return kLeast;
}

uint32_t guessed_mpixels(Codec codec, unsigned threads) noexcept {
    // dav1d and FFmpeg's HEVC on a core of a laptop of 2018: some 30 million
    // pixels a second of a screen's pictures; H.264 half as fast again.
    const unsigned counted = std::clamp(threads == 0 ? 4u : threads, 1u, 16u);
    return counted * (codec == Codec::H264 ? 45 : 30);
}

ViewerReach reach_of(const Presence& viewer, std::span<const Codec> codecs, uint32_t frame_rate,
                     double aspect, uint32_t most_lines) {
    const uint32_t screen = lines_for_screen(viewer.screen_lines);
    const Codec first = codecs.empty() ? Codec::AV1 : codecs.front();
    if (viewer.decodes.empty()) return {first, screen};
    const uint32_t enough = std::min({as_limit(screen), kEnoughLines, as_limit(most_lines)});
    std::optional<ViewerReach> best;
    for (const Codec codec : codecs) {
        const VideoDecoding* decoding = viewer.decoding(codec);
        if (!decoding) continue;
        const uint32_t lines =
            fewer_lines(screen, lines_for_decoder(decoding->mpixels, frame_rate, aspect));
        if (as_limit(lines) >= enough) return {codec, lines};
        if (!best || as_limit(lines) > as_limit(best->lines)) best = ViewerReach{codec, lines};
    }
    return best.value_or(ViewerReach{first, screen});
}

uint32_t screen_for_all(std::span<const std::optional<Presence>> viewers) noexcept {
    uint32_t largest = 0;
    for (const std::optional<Presence>& viewer : viewers) {
        if (!viewer || viewer->screen_lines == 0) return 0;
        largest = std::max(largest, viewer->screen_lines);
    }
    return largest;
}

SimulcastPlan plan_layers(std::span<const SimulcastViewer> viewers, size_t most_layers,
                          uint32_t top_lines, uint32_t source_lines, Codec preferred,
                          const EncoderLimits& encoders) {
    most_layers = std::max<size_t>(most_layers, 1);
    // No more than asked; and as many as the pictures have or more is all
    // one: as asked.
    const auto normal = [&](uint32_t lines) {
        lines = fewer_lines(lines, top_lines);
        return source_lines != 0 && as_limit(lines) >= source_lines ? top_lines : lines;
    };
    SimulcastPlan plan;
    if (viewers.empty()) {
        plan.layers.push_back({preferred, normal(top_lines)});
        return plan;
    }

    struct Group {
        LayerPlan layer;
        std::vector<size_t> members;
    };
    std::vector<Group> groups;
    for (size_t i = 0; i < viewers.size(); ++i) {
        const LayerPlan wants{viewers[i].reach.codec, normal(viewers[i].reach.lines)};
        const auto group = std::ranges::find(groups, wants, &Group::layer);
        if (group != groups.end()) {
            group->members.push_back(i);
        } else {
            groups.push_back({wants, {i}});
        }
    }
    const auto decodes = [&](size_t viewer, Codec codec) {
        const SimulcastViewer& v = viewers[viewer];
        return v.decodes.empty() || v.reach.codec == codec ||
               std::ranges::find(v.decodes, codec) != v.decodes.end();
    };
    const auto all_decode = [&](const Group& group, Codec codec) {
        return std::ranges::all_of(group.members, [&](size_t i) { return decodes(i, codec); });
    };
    // The layer a viewer that took `takes` lines goes to where its own is not
    // sent: of those it decodes, the one of the most lines no more than that,
    // or the fewest it decodes, or the fewest.
    const auto place = [&](size_t viewer, uint32_t takes) {
        const auto lines = [&](size_t g) { return as_limit(groups[g].layer.lines); };
        std::optional<size_t> to;
        for (size_t g = 0; g < groups.size(); ++g) {
            if (decodes(viewer, groups[g].layer.codec) && lines(g) <= as_limit(takes) &&
                (!to || lines(g) > lines(*to)))
                to = g;
        }
        if (!to) {  // none of no more lines: the fewest it decodes
            for (size_t g = 0; g < groups.size(); ++g) {
                if (decodes(viewer, groups[g].layer.codec) && (!to || lines(g) < lines(*to)))
                    to = g;
            }
        }
        if (!to) {  // none it decodes: the fewest
            for (size_t g = 0; g < groups.size(); ++g) {
                if (!to || lines(g) < lines(*to)) to = g;
            }
        }
        return *to;
    };

    // No more layers in software than the encoders allow, nor more than one
    // of a codec untried: those of the most lines kept, the viewers of the
    // rest on what they take otherwise.
    const auto among = [](std::span<const Codec> codecs, Codec codec) {
        return std::ranges::find(codecs, codec) != codecs.end();
    };
    const auto room = [&](Codec codec) {
        if (among(encoders.software, codec)) {
            const auto in_software = std::ranges::count_if(groups, [&](const Group& group) {
                return among(encoders.software, group.layer.codec);
            });
            return size_t(in_software) < std::max<size_t>(encoders.most_software, 1);
        }
        if (among(encoders.untried, codec))
            return std::ranges::none_of(
                groups, [&](const Group& group) { return group.layer.codec == codec; });
        return true;
    };
    plan.moved.assign(viewers.size(), false);
    // One layer is within them whatever it is: merged below into one that
    // all take, not the largest kept for those who take less.
    if (most_layers > 1 && (!encoders.software.empty() || !encoders.untried.empty())) {
        std::ranges::stable_sort(groups, [](const Group& a, const Group& b) {
            if (as_limit(a.layer.lines) != as_limit(b.layer.lines))
                return as_limit(a.layer.lines) > as_limit(b.layer.lines);
            return a.members.size() > b.members.size();
        });
        std::vector<Group> all = std::move(groups);
        groups.clear();
        std::vector<std::pair<size_t, uint32_t>> left;  ///< each viewer, and the lines it took
        for (Group& group : all) {
            if (room(group.layer.codec)) {
                groups.push_back(std::move(group));
            } else {
                for (const size_t i : group.members) left.emplace_back(i, group.layer.lines);
            }
        }
        for (const auto& [i, took] : left) {
            plan.moved[i] = true;
            if (const std::optional<ViewerReach>& otherwise = viewers[i].otherwise) {
                const LayerPlan wants{otherwise->codec, normal(otherwise->lines)};
                const auto group = std::ranges::find(groups, wants, &Group::layer);
                if (group != groups.end()) {
                    group->members.push_back(i);
                    continue;
                }
                if (room(wants.codec)) {
                    groups.push_back({wants, {i}});
                    continue;
                }
            }
            groups[place(i, took)].members.push_back(i);
        }
    }

    while (groups.size() > most_layers) {
        // The merge that loses the fewest steps: a group into one of no more
        // lines, in a codec it decodes.
        std::optional<std::pair<size_t, size_t>> merge;
        double merge_cost = 0;
        for (size_t a = 0; a < groups.size(); ++a) {
            for (size_t b = 0; b < groups.size(); ++b) {
                const LayerPlan& from = groups[a].layer;
                const LayerPlan& into = groups[b].layer;
                if (a == b || as_limit(into.lines) > as_limit(from.lines) ||
                    !all_decode(groups[a], into.codec)) {
                    continue;
                }
                const double cost =
                    double(groups[a].members.size()) *
                    (rank(into.lines) - rank(from.lines) + (into.codec != from.codec ? 0.5 : 0));
                if (!merge || cost < merge_cost) {
                    merge = std::pair{a, b};
                    merge_cost = cost;
                }
            }
        }
        if (merge) {
            const auto [a, b] = *merge;
            groups[b].members.insert(groups[b].members.end(), groups[a].members.begin(),
                                     groups[a].members.end());
            groups.erase(groups.begin() + ptrdiff_t(a));
            continue;
        }
        // No group decodes another's codec: the smallest goes, each of its
        // viewers to the layer of the most lines it takes that it decodes, or
        // the fewest it decodes, or the fewest.
        const auto smallest = std::ranges::min_element(
            groups, {}, [](const Group& group) { return group.members.size(); });
        const Group gone = *smallest;
        groups.erase(smallest);
        for (const size_t i : gone.members) groups[place(i, gone.layer.lines)].members.push_back(i);
    }

    std::ranges::stable_sort(groups, std::ranges::greater{},
                             [](const Group& group) { return as_limit(group.layer.lines); });
    plan.layer_of.resize(viewers.size());
    for (size_t g = 0; g < groups.size(); ++g) {
        plan.layers.push_back(groups[g].layer);
        for (const size_t i : groups[g].members) plan.layer_of[i] = g;
    }
    return plan;
}

std::optional<size_t> choose_layer(const ViewerReach& reach, const Presence& viewer,
                                   std::span<const StreamDescription> layers) {
    const auto decodes = [&](const StreamDescription& layer) {
        return viewer.decodes.empty() || viewer.decoding(layer.codec) != nullptr;
    };
    const double takes = double(as_limit(reach.lines)) * kSlack;
    std::optional<size_t> best;
    for (size_t i = 0; i < layers.size(); ++i) {
        if (!decodes(layers[i]) || lines_of(layers[i]) > takes) continue;
        if (!best) {
            best = i;
            continue;
        }
        const uint32_t lines = lines_of(layers[i]);
        const uint32_t best_lines = lines_of(layers[*best]);
        if (lines > best_lines || (lines == best_lines && layers[i].codec == reach.codec &&
                                   layers[*best].codec != reach.codec)) {
            best = i;
        }
    }
    if (best) return best;
    for (size_t i = 0; i < layers.size(); ++i) {
        if (decodes(layers[i]) && (!best || lines_of(layers[i]) < lines_of(layers[*best]))) {
            best = i;
        }
    }
    return best;
}

bool PathCeilings::narrow(uint64_t capacity, uint64_t needs,
                          std::span<const std::optional<uint64_t>> others) noexcept {
    return capacity * 2 < needs &&
           std::ranges::any_of(others, [&](const std::optional<uint64_t>& other) {
               return !other || *other >= capacity * 2;
           });
}

uint32_t PathCeilings::ceiling(uint64_t capacity, std::span<const std::optional<uint64_t>> others,
                               uint32_t lines, uint32_t frame_rate, double aspect,
                               uint32_t at_1080p60) noexcept {
    if (lines == 0) return 0;
    const uint32_t needs = bitrate_for_size(uint32_t(lines * aspect) / 2 * 2, lines,
                                            std::max(frame_rate, 1u), at_1080p60);
    if (!narrow(capacity, needs, others)) return 0;
    const uint32_t held = lines_for_path(capacity, frame_rate, aspect, at_1080p60);
    return held < lines ? held : 0;
}

void PathCeilings::hold(const PeerId& viewer, uint32_t lines, Timestamp now) {
    Held& held = held_[viewer];
    if (held.held > Duration::zero() && now < held.until) {
        held.lines = fewer_lines(held.lines, lines);
        return;
    }
    const Duration hold = held.held > Duration::zero() && now - held.until < kFailedWithin
                              ? std::min<Duration>(held.held * 2, kHeldMost)
                              : Duration{kHeldFirst};
    held = Held{lines, now + hold, hold};
}

uint32_t PathCeilings::lines(const PeerId& viewer, Timestamp now) const {
    const auto held = held_.find(viewer);
    return held != held_.end() && now < held->second.until ? held->second.lines : 0;
}

std::optional<Timestamp> PathCeilings::until(const PeerId& viewer) const {
    const auto held = held_.find(viewer);
    if (held == held_.end() || held->second.held == Duration::zero()) return std::nullopt;
    return held->second.until;
}

void PathCeilings::forget(const PeerId& viewer) { held_.erase(viewer); }

std::optional<uint32_t> DecoderSpeed::look(const Look& look, uint32_t said, Timestamp now) {
    if (look.width == 0 || look.height == 0 || look.over <= Duration::zero()) return std::nullopt;
    const double seconds = std::chrono::duration<double>(look.over).count();
    const double decoding = std::chrono::duration<double>(look.decoding).count();
    const double pixels = double(look.width) * look.height;
    const double rate = double(look.pictures) / seconds;
    const double load = pixels * rate / 1e6;  ///< Mpx/s decoded
    const double busy = decoding / seconds;

    // Behind: what it manages told at once, and held to.
    const bool behind = (look.fell_behind && busy >= kBusyBehind) || busy >= kBusyAll;
    if (behind && look.pictures > 0 && decoding > 0) {
        const auto managed =
            uint32_t(std::clamp(pixels * double(look.pictures) / decoding / 1e6, 1.0, 1e6));
        hold(managed, now);
        if (said != 0 && managed >= said * (1 - kSpeedNews)) return std::nullopt;  // said already
        told_at_ = now;
        return managed;
    }

    if (look.pictures < kMeasuredPictures || look.slow <= Duration::zero()) return std::nullopt;
    const double slow = std::chrono::duration<double>(look.slow).count();
    const auto measured = uint32_t(std::min(pixels / slow / 1e6, 1e6));
    uint32_t told = 0;
    if (said == 0) {
        told = measured;
    } else if (rate >= kMovingRate && measured > said * (1 + kSpeedNews)) {
        told = uint32_t(std::min<uint64_t>(measured, uint64_t(said) * 2));
    } else if (measured < said * (1 - kSpeedNews) && load > measured * kDecodeRoom) {
        told = measured;
    }
    // No faster than it was held to since it fell behind.
    if (const uint32_t most = ceiling(now); most != 0 && told > said)
        told = std::min(told, std::max(most, said));
    if (told == 0 || told == said) return std::nullopt;
    if (told_at_ && now - *told_at_ < kSpeedToldEvery) return std::nullopt;
    told_at_ = now;
    return told;
}

uint32_t DecoderSpeed::ceiling(Timestamp now) const noexcept {
    return held_ > Duration::zero() && now < until_ ? ceiling_ : 0;
}

void DecoderSpeed::hold(uint32_t mpixels, Timestamp now) {
    if (held_ > Duration::zero() && now < until_) {
        ceiling_ = std::min(ceiling_, mpixels);
        return;
    }
    const Duration hold = held_ > Duration::zero() && now - until_ < kFailedWithin
                              ? std::min<Duration>(held_ * 2, kHeldMost)
                              : Duration{kHeldFirst};
    ceiling_ = mpixels;
    until_ = now + hold;
    held_ = hold;
}

}  // namespace ratcast
