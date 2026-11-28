#pragma once

/**
 * @file quality_log.h
 * @brief How a call's quality changes, as it changes: the spells of trouble
 * a minute's report averages away.
 *
 * Fed each report a CallMonitor makes, every second or so, a QualityLog
 * follows each part of the call (report_parts()) through its spells of
 * trouble and tells of them:
 *   - as one starts: poor at once, fair once it has been so for kFairTold,
 *     so that what rate control and the jitter buffer make fair for a second
 *     now and then is no spell — with the reason and the part's line;
 *   - as it goes on with a reason it has not had, no less bad than the worst
 *     so far (poor after fair, or another reason of the same);
 *   - as it ends: the part good again for kGoodAgain, gone (its stream or
 *     peer), or the call over (finish()) — how long it lasted, the worst it
 *     was and what it added up to (frames lost and late, sound made up, the
 *     longest gap between pictures, the most a path's round trip took).
 * A spell lasts from the first report that is not good to the last, good
 * ones shorter than kGoodAgain between them included.
 */

#include <chrono>
#include <map>
#include <string>
#include <vector>

#include "ratcast/client/call_monitor.h"
#include "ratcast/core/time.h"

namespace ratcast {

struct QualityEvent {
    /// What it tells of: a spell's start or worse, or Good as it ends.
    Quality quality = Quality::Good;
    std::string text;
};

class QualityLog {
public:
    /// A part fair for this long, a spell's good reports aside, is told of.
    static constexpr Duration kFairTold = std::chrono::seconds(3);
    /// Good for this long, a part's spell is over.
    static constexpr Duration kGoodAgain = std::chrono::seconds(3);

    /// What `report` changes, in its parts' order, then the parts gone.
    std::vector<QualityEvent> update(const CallReport& report);
    /// Every spell ended with the call.
    std::vector<QualityEvent> finish();

private:
    struct Spell {
        bool told = false;
        Quality worst = Quality::Good;
        std::string worst_reason;
        std::vector<std::string> reasons;  ///< told of
        Duration elapsed{};                ///< since it started
        Duration length{};                 ///< to the end of its last report that was not good
        Duration bad{};                    ///< its reports that were not good, added up
        Duration good{};                   ///< since the last that was not
        std::vector<ReportTally> tallies;
    };

    static void add(Spell& spell, const std::vector<ReportTally>& tallies);
    static std::string summary(const Spell& spell);

    std::map<std::string, Spell> spells_;
};

}  // namespace ratcast
