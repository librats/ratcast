#include "ratcast/client/quality_log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace ratcast {
namespace {

double seconds(Duration d) { return std::chrono::duration<double>(d).count(); }

/// "lost 37", "made up 340 ms", "rtt up to 180 ms", "loss up to 6.1%".
std::string tally_text(const ReportTally& tally) {
    const char* most = tally.fold == ReportTally::Fold::Max ? " up to" : "";
    const std::string_view unit = tally.unit;
    char text[96];
    if (unit == "%") {
        std::snprintf(text, sizeof text, "%s%s %.1f%%", tally.name, most, tally.value);
    } else {
        std::snprintf(text, sizeof text, "%s%s %.0f%s%s", tally.name, most, tally.value,
                      unit.empty() ? "" : " ", tally.unit);
    }
    return text;
}

/// "pictures of 1a2b3c4d poor: frames lost | <its line> | cpu 42%".
std::string trouble(const ReportPart& part, std::string_view how, const CallReport& report) {
    char cpu[32];
    std::snprintf(cpu, sizeof cpu, " | cpu %.0f%%", report.cpu);
    return part.name + " " + std::string(how) + ": " + part.verdict.reason + " | " + part.line +
           cpu;
}

}  // namespace

void QualityLog::add(Spell& spell, const std::vector<ReportTally>& tallies) {
    const bool same =
        spell.tallies.size() == tallies.size() &&
        std::ranges::equal(spell.tallies, tallies, [](const ReportTally& a, const ReportTally& b) {
            return std::string_view(a.name) == b.name;
        });
    if (!same) {
        spell.tallies = tallies;
        return;
    }
    for (size_t i = 0; i < tallies.size(); ++i) {
        ReportTally& kept = spell.tallies[i];
        kept.value = kept.fold == ReportTally::Fold::Sum ? kept.value + tallies[i].value
                                                         : std::max(kept.value, tallies[i].value);
    }
}

std::string QualityLog::summary(const Spell& spell) {
    char head[64];
    std::snprintf(head, sizeof head, "%.1f s of trouble, worst ", seconds(spell.length));
    std::string text = head + std::string(to_string(spell.worst)) + ": " + spell.worst_reason;
    const char* separator = "; ";
    for (const ReportTally& tally : spell.tallies) {
        if (tally.value == 0) continue;
        text += separator + tally_text(tally);
        separator = ", ";
    }
    return text;
}

std::vector<QualityEvent> QualityLog::update(const CallReport& report) {
    std::vector<QualityEvent> events;
    std::vector<std::string> seen;
    for (const ReportPart& part : report_parts(report)) {
        seen.push_back(part.name);
        if (part.aim_ms) {
            const auto [aim, first] = aims_.try_emplace(part.name, *part.aim_ms);
            const double moved = std::abs(*part.aim_ms - aim->second);
            if (!first && moved >= kAimMoveMs && moved >= aim->second * kAimShare) {
                char text[96];
                std::snprintf(text, sizeof text, ": delay aimed at %.0f ms, %s from %.0f | ",
                              *part.aim_ms, *part.aim_ms > aim->second ? "up" : "down",
                              aim->second);
                events.push_back({*part.aim_ms > aim->second ? Quality::Fair : Quality::Good,
                                  part.name + text + part.line});
                aim->second = *part.aim_ms;
            }
        }
        const Quality quality = part.verdict.quality;
        auto it = spells_.find(part.name);
        if (it == spells_.end()) {
            if (quality == Quality::Good) continue;
            it = spells_.emplace(part.name, Spell{}).first;
        }
        Spell& spell = it->second;
        add(spell, part.tallies);
        spell.elapsed += report.interval;

        if (quality == Quality::Good) {
            spell.good += report.interval;
            if (spell.good < kGoodAgain) continue;
            if (spell.told)
                events.push_back({Quality::Good, part.name + " good again: " + summary(spell)});
            spells_.erase(it);
            continue;
        }

        spell.good = {};
        spell.length = spell.elapsed;
        spell.bad += report.interval;
        if (quality > spell.worst) {
            spell.worst = quality;
            spell.worst_reason = part.verdict.reason;
        }
        if (!spell.told) {
            if (quality == Quality::Fair && spell.bad < kFairTold) continue;
            spell.told = true;
            spell.reasons.push_back(part.verdict.reason);
            char how[32];
            if (quality == Quality::Fair) {
                std::snprintf(how, sizeof how, "fair for %.1f s", seconds(spell.length));
            } else {
                std::snprintf(how, sizeof how, "%s", to_string(quality));
            }
            events.push_back({quality, trouble(part, how, report)});
        } else if (quality == spell.worst &&
                   std::ranges::find(spell.reasons, part.verdict.reason) == spell.reasons.end()) {
            spell.reasons.push_back(part.verdict.reason);
            events.push_back({quality, trouble(part, to_string(quality), report)});
        }
    }

    std::erase_if(
        aims_, [&](const auto& aim) { return std::ranges::find(seen, aim.first) == seen.end(); });
    for (auto it = spells_.begin(); it != spells_.end();) {
        if (std::ranges::find(seen, it->first) != seen.end()) {
            ++it;
            continue;
        }
        if (it->second.told) {
            events.push_back({Quality::Good, it->first + " gone: " + summary(it->second)});
        }
        it = spells_.erase(it);
    }
    return events;
}

std::vector<QualityEvent> QualityLog::finish() {
    std::vector<QualityEvent> events;
    for (const auto& [name, spell] : spells_) {
        if (!spell.told) continue;
        events.push_back({Quality::Good,
                          name +
                              (spell.good > Duration{} ? " good again: " : " as the call ends: ") +
                              summary(spell)});
    }
    spells_.clear();
    aims_.clear();
    return events;
}

}  // namespace ratcast
