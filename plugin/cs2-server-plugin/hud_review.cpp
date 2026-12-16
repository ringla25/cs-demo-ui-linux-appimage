#include "hud_review.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "hud_contract.h"
#include "hud_follow.h"
#include "hud_history_store.h"
#include "hud_keys.h"
#include "hud_kills.h"
#include "hud_playback.h"
#include "hud_player_key.h"
#include "hud_settings.h"
#include "hud_shot_index.h"
#include "log.h"
#include "playback_overlay.h"
#include "playback_overlay_state.h"
#include "player_controllers.h"
#include "player_slots.h"
#include "plugin.h"
#include "win_files.h"

static HudFollow follow;
static bool isFollowTargetSeen = false;
static bool hasLoggedFollowMissing = false;
static int followSpectates = 0;
static std::chrono::steady_clock::time_point followStart;
static constexpr double kFollowWaitSeconds = 30.0;
static constexpr double kFollowWaitForFileSeconds = 90.0;

static void FollowJumpedPlayer(const HudFrameReading& snapshot) {
    if (snapshot.isValid && follow.Choose(HudPlayerKey(snapshot.steamId, snapshot.controllerIndex))) {
        Log("HUD: follow: now player %llu: a jump to their shot", (unsigned long long)follow.Target());
    }
}

static void FollowKillPlayer(uint64_t player) {
    if (follow.Choose(player)) {
        Log("HUD: follow: now player %llu: a jump to their kill", (unsigned long long)follow.Target());
    }
}

static void FollowHomePlayer(uint64_t player) {
    if (follow.Choose(player)) {
        Log("HUD: follow: back to player %llu after the other player's eyes", (unsigned long long)follow.Target());
    }
}

void HudStartFollow() {
    const char* value = getenv(kHudEnvFollowPlayer);
    uint64_t steamId = value != NULL ? strtoull(value, NULL, 10) : 0;
    follow.Start(steamId);
    isFollowTargetSeen = false;
    hasLoggedFollowMissing = false;
    followSpectates = 0;
    followStart = std::chrono::steady_clock::now();
    if (steamId != 0) {
        Log("%s%llu (%s)", kHudLogFollowPlayer, (unsigned long long)steamId, kHudEnvFollowPlayer);
    }
}

void HudUpdateFollow(const HudReviewFrame& frame) {
    if (!follow.IsActive()) {
        return;
    }
    const HudFrameReading& snapshot = frame.snapshot;
    auto now = std::chrono::steady_clock::now();
    HudFollowInput input;
    SpectatedPlayer spectated;
    input.spectated =
        GetSpectatedPlayer(&spectated) ? HudPlayerKey(spectated.steamId, spectated.controllerEntityIndex) : 0;
    int slot = -1;
    PlayerController controllers[maxPlayerSlots];
    int count = ListPlayerControllers(controllers, maxPlayerSlots);
    for (int i = 0; i < count; i++) {
        if (!controllers[i].isHltv &&
            HudPlayerKey(controllers[i].steamId, controllers[i].entityIndex) == follow.Target()) {
            input.isTargetPresent = true;
            input.isTargetAlive = controllers[i].isAlive;
            slot = controllers[i].entityIndex - 1;
        }
    }
    input.isSeek = frame.isSeek;
    input.canAct = !snapshot.isSkipping;
    input.nowSeconds = std::chrono::duration<double>(now.time_since_epoch()).count();

    if (input.isTargetPresent && !isFollowTargetSeen) {
        isFollowTargetSeen = true;
        Log("%s%llu%s (slot %d)", kHudLogFollowPlayer, (unsigned long long)follow.Target(), kHudLogFollowIsIn, slot);
    } else if (!isFollowTargetSeen && !hasLoggedFollowMissing) {
        double waited = std::chrono::duration<double>(now - followStart).count();
        double timeout = frame.historyFilePath.empty() ? kFollowWaitSeconds : kFollowWaitForFileSeconds;
        bool isMissing =
            frame.historyFile.IsOpen() ? HudFindFilePlayer(frame.historyFile, follow.Target()) < 0 : waited > timeout;
        if (isMissing) {
            hasLoggedFollowMissing = true;
            Log("%s%llu %s; the camera is left as it is", kHudLogFollowPlayer, (unsigned long long)follow.Target(),
                kHudLogFollowIsNotIn);
        }
    }

    switch (follow.Update(input)) {
        case HudFollowEvent::Spectate:
            if (slot >= 0) {
                SpectatePlaybackPlayer(slot);
                followSpectates++;
                if (followSpectates <= 3 || followSpectates % 20 == 0) {
                    Log("HUD: follow: camera to player %llu (slot %d, tick %d)", (unsigned long long)follow.Target(),
                        slot, snapshot.tick);
                }
            }
            break;
        case HudFollowEvent::SwitchedByHand:
            Log("HUD: follow: now player %llu: the camera was moved to them by hand (tick %d)",
                (unsigned long long)follow.Target(), snapshot.tick);
            break;
        case HudFollowEvent::Paused:
            Log("HUD: follow: paused, free camera (tick %d)", snapshot.tick);
            break;
        default:
            break;
    }
    if (input.spectated == follow.Target() && followSpectates > 0) {
        Log("HUD: follow: camera on player %llu (tick %d)", (unsigned long long)follow.Target(), snapshot.tick);
        followSpectates = 0;
    }
}

struct ReviewJob {
    std::atomic<bool> isDone{false};
    bool isOk = false;
    std::vector<std::vector<int>> badShotFileTicks;
    bool hasKills = false;
    std::vector<HudKillStop> killStops;
    std::vector<HudFilePlayer> players;
    double milliseconds = 0.0;
    std::string error;

    const char* PlayerName(int row) const {
        return row >= 0 && row < (int)players.size() ? players[(size_t)row].name.c_str() : "?";
    }
};
static std::shared_ptr<ReviewJob> reviewJob;
static bool hasLoggedReview = false;

struct ReviewStepKey {
    int row;
    int offset;
    size_t sourceCount;

    bool operator==(const ReviewStepKey& other) const {
        return row == other.row && offset == other.offset && sourceCount == other.sourceCount;
    }
    bool operator!=(const ReviewStepKey& other) const { return !(*this == other); }
};

struct ReviewStepList {
    std::optional<ReviewStepKey> key;
    std::vector<int> ticks;
    std::vector<int> stopIndexes;
};
// One per HudStepMode, in demo ticks.
static ReviewStepList stepLists[kHudStepModeCount];
// A step pressed: the mode plus one, negative for back.
static std::atomic<int> requestedStep{0};
static std::atomic<int> requestedTickStep{0};
static std::atomic<int> requestedReplayTick{-1};
static int landedShotTick = -1;
static HudLandingTracker landing;
static std::chrono::steady_clock::time_point landingStart;

static int landedKill = -1;
static HudLanding landedKillLanding;
static bool isVictimView = false;
static std::atomic<bool> requestedKillerPov{false};
// The player a duel step or KILLER POV started from: the other player's eyes always lead back to them.
static int homeRow = -1;
static int watchedRow = -1;
static int watchedBeforeRow = -1;

constexpr int kSeenShotLookTicks = 32;
struct SeenShot {
    int kill = -1;
    bool isKnown = false;
    float latencyTicks = 0.f;
    float speed = 0.f;
};
static SeenShot seenShot;

static void StartReview(const std::wstring& path) {
    auto job = std::make_shared<ReviewJob>();
    reviewJob = job;
    hasLoggedReview = false;
    std::thread([job, path]() {
        auto start = std::chrono::steady_clock::now();
        try {
            HudHistoryFile file;
            HudFileReview review;
            if (file.Open(HudPathArg(path), &job->error) && HudReviewFile(file, &review, &job->error)) {
                job->badShotFileTicks.resize(review.bursts.size());
                for (size_t player = 0; player < review.bursts.size(); player++) {
                    job->badShotFileTicks[player] =
                        HudDuelBadShotTicks(review.bursts[player], file.Kills(), (int)player, file.TickInterval());
                }
                if (review.hasKills) {
                    job->hasKills = true;
                    job->killStops = review.killStops;
                    job->players = file.Players();
                }
                job->isOk = true;
            }
        } catch (const std::exception& exception) {
            job->error = exception.what();
            job->isOk = false;
        }
        job->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        job->isDone = true;
    }).detach();
}

bool HudResumeAtMostRealTime(float timeScale) {
    bool isFast = timeScale > 1.f;
    if (isFast) {
        QueueEngineCommand("demo_timescale 1");
    }
    QueueEngineCommand("demo_resume");
    return isFast;
}

static void LandOnShot(const HudFrameReading& snapshot, int shotTick, int tick) {
    landing.Start(shotTick, tick);
    const HudLanding& target = landing.Landing();
    QueueSeek(target.seekTick, snapshot.isValid ? snapshot.steamId : 0);
    bool isFast = HudResumeAtMostRealTime(snapshot.timeScale);
    landedShotTick = shotTick;
    landedKill = -1;
    isVictimView = false;
    homeRow = -1;
    landingStart = std::chrono::steady_clock::now();
    Log("HUD: landing on the shot at tick %d: playing from tick %d%s, pausing at tick %d", shotTick, target.seekTick,
        isFast ? " at 1x" : "", target.pauseTick);
    FollowJumpedPlayer(snapshot);
}

static HudTickStepper tickStepper;
static int tickStepLead = 0;
static uint64_t tickStepSteamId = 0;

static double NowSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void RunStepOrder(const HudStepOrder& order) {
    char command[64];
    switch (order.command) {
        case HudStepCommand::StepOne:
            QueueEngineCommand("demo_step_tick");
            break;
        case HudStepCommand::PauseAt:
            if (order.resumesFirst) {
                QueueEngineCommand("demo_resume");
            }
            // CS2 counts this tick as the server did.
            snprintf(command, sizeof(command), "demo_pauseatservertick %d", order.demoTick + tickStepLead);
            QueueEngineCommand(command);
            break;
        case HudStepCommand::Seek:
            if (order.pausesFirst) {
                QueueEngineCommand("demo_pause");
            }
            QueueSeek(order.demoTick, tickStepSteamId);
            break;
        default:
            break;
    }
}

static void StepTick(const HudReviewFrame& frame, int tick, int direction) {
    const HudFrameReading& snapshot = frame.snapshot;
    landing.Stop();
    int lead = 0;
    bool hasLead = frame.shownLead(tick, &lead);
    tickStepLead = lead;
    tickStepSteamId = snapshot.isValid ? snapshot.steamId : 0;
    HudStepOrder order = tickStepper.Press(direction, tick, snapshot.isPaused, hasLead, NowSeconds());
    RunStepOrder(order);
    const char* how = order.command == HudStepCommand::StepOne   ? "CS2's own step, tick"
                      : order.command == HudStepCommand::PauseAt ? "pausing on tick"
                      : order.command == HudStepCommand::Seek    ? "seeking to tick"
                                                                 : "nothing to do, tick";
    int shown =
        order.command == HudStepCommand::PauseAt || order.command == HudStepCommand::Seek ? order.demoTick : tick;
    Log("HUD: tick step %s from tick %d: %s %d%s", direction > 0 ? "forward" : "back", tick, how, shown,
        hasLead ? "" : " (server tick unknown)");
}

static void UpdateTickStep(const HudFrameReading& snapshot, int tick) {
    HudStepOrder order = tickStepper.Update(tick, snapshot.isPaused, snapshot.isSkipping, NowSeconds());
    if (order.command != HudStepCommand::None) {
        RunStepOrder(order);
        Log("HUD: tick step: seek landed at tick %d, playing on to tick %d", tick, order.demoTick);
    }
}

static HudLandingStep UpdateLanding(const HudReviewFrame& frame, int tick) {
    const HudFrameReading& snapshot = frame.snapshot;
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - landingStart).count();
    int landingPauseTick = landing.Landing().pauseTick;
    HudLandingStep step = landing.Update(tick, frame.isSeek, snapshot.isSkipping, snapshot.isPaused, seconds);
    switch (step) {
        case HudLandingStep::Pause:
            QueueEngineCommand("demo_pause");
            Log("HUD: landed: paused at tick %d, %d ticks after tick %d", tick, tick - landing.AnchorTick(),
                landing.AnchorTick());
            break;
        case HudLandingStep::Dropped:
            Log("HUD: landing dropped at tick %d: playback went elsewhere", tick);
            break;
        case HudLandingStep::TimedOut:
            Log("HUD: landing dropped: playback didn't reach tick %d", landingPauseTick);
            break;
        default:
            break;
    }
    return step;
}

static void LandOnKill(const HudFrameReading& snapshot, int stopIndex, bool isVictim, int tick, int offset,
                       const HudLanding& target) {
    const ReviewJob& job = *reviewJob;
    const HudKillStop& stop = job.killStops[(size_t)stopIndex];
    int killTick = stop.kill.tick - offset;
    landing.Start(target, killTick, tick);
    int player = isVictim ? stop.victim : stop.killer;
    bool isKnown = player >= 0 && player < (int)job.players.size();
    uint64_t steamId = isKnown ? job.players[(size_t)player].steamId : 0;
    int controller = isKnown ? job.players[(size_t)player].controllerIndex : 0;
    QueueSeek(target.seekTick, steamId);
    bool isFast = HudResumeAtMostRealTime(snapshot.timeScale);
    landedShotTick = -1;
    landedKill = stopIndex;
    landedKillLanding = target;
    isVictimView = isVictim;
    seenShot = {};
    landingStart = std::chrono::steady_clock::now();
    Log("HUD: landing on kill %d at tick %d (%s > %s): playing from tick %d%s in the %s's eyes, pausing at tick %d",
        stop.number, killTick, job.PlayerName(stop.killer), job.PlayerName(stop.victim), target.seekTick,
        isFast ? " at 1x" : "", isVictim ? "victim" : "killer", target.pauseTick);
    if (isKnown) {
        FollowKillPlayer(HudPlayerKey(steamId, controller));
    }
}

static uint64_t PlayerKeyOf(const ReviewJob& job, int row) {
    if (row < 0 || row >= (int)job.players.size()) {
        return 0;
    }
    const HudFilePlayer& player = job.players[(size_t)row];
    return HudPlayerKey(player.steamId, player.controllerIndex);
}

// The row of the player whose eyes the landed kill plays in, when they aren't the home player; else -1.
static int AwayRow(const ReviewJob* job) {
    if (job == nullptr || homeRow < 0 || landedKill < 0 || landedKill >= (int)job->killStops.size()) {
        return -1;
    }
    const HudKillStop& stop = job->killStops[(size_t)landedKill];
    int row = isVictimView ? stop.victim : stop.killer;
    return row != homeRow ? row : -1;
}

// Back to where the landed kill's replay starts, paused, in the home player's eyes.
static void GoHome(const ReviewJob& job, int tick, const char* why) {
    const HudKillStop& stop = job.killStops[(size_t)landedKill];
    bool isKnown = homeRow < (int)job.players.size();
    landing.Stop();
    QueueEngineCommand("demo_pause");
    QueueSeek(landedKillLanding.seekTick, isKnown ? job.players[(size_t)homeRow].steamId : 0);
    isVictimView = stop.victim == homeRow;
    seenShot = {};
    Log("HUD: back in %s's eyes (%s): from tick %d to tick %d, paused", job.PlayerName(homeRow), why, tick,
        landedKillLanding.seekTick);
    FollowHomePlayer(PlayerKeyOf(job, homeRow));
}

static void ForgetLandedKill(const ReviewJob* job) {
    int away = AwayRow(job);
    if (away >= 0 && follow.Target() == PlayerKeyOf(*job, away)) {
        FollowHomePlayer(PlayerKeyOf(*job, homeRow));
    }
    landedKill = -1;
    isVictimView = false;
    homeRow = -1;
}

// The victim's latency comes from their own command, kept only around the tick on screen: read as the shot passes.
static void UpdateSeenShot(const HudReviewFrame& frame, const ReviewJob& job, int stopIndex, int tick, int offset) {
    const HudKillStop& stop = job.killStops[(size_t)stopIndex];
    if (seenShot.kill != stopIndex) {
        seenShot = {};
        seenShot.kill = stopIndex;
    }
    int shotTick = stop.shot.fileTick - offset;
    int lead = 0;
    bool isVictimKnown = stop.victim >= 0 && stop.victim < (int)job.players.size();
    if (seenShot.isKnown || !isVictimKnown || tick < shotTick || tick > shotTick + kSeenShotLookTicks ||
        !frame.shownLead(tick, &lead)) {
        return;
    }
    float latency = 0.f;
    float speed = 0.f;
    float seenFileTick = 0.f;
    int slot = job.players[(size_t)stop.victim].controllerIndex - 1;
    if (HudLatencyAt(slot, shotTick + lead, &latency)) {
        seenFileTick = HudSeenTick(stop.shot.fileTick, latency);
    }
    if (!(latency > 0.f) || !HudFileSpeedAt(frame.historyFile, stop.killer, seenFileTick, &speed)) {
        return;
    }
    seenShot.isKnown = true;
    seenShot.latencyTicks = latency;
    seenShot.speed = speed;
    Log("HUD: kill %d in the victim's eyes: %s fired at %.1f u/s on tick %d; %s's screen was %.2f ticks behind, on "
        "tick "
        "%.2f: %.1f u/s",
        stop.number, job.PlayerName(stop.killer), stop.shot.speed, shotTick, job.PlayerName(stop.victim), latency,
        seenFileTick - (float)offset, speed);
}

// Every step follows the player on screen. While a landed kill is on its way or in the other player's eyes, they
// follow the player it was landed for: the home player, or a kill step's killer.
static int StepPlayerRow(const HudReviewFrame& frame, const ReviewJob& job) {
    int onScreen = frame.historyFile.FindPlayer(frame.snapshot.steamId, frame.snapshot.controllerIndex);
    if (landedKill < 0 || landedKill >= (int)job.killStops.size()) {
        return onScreen;
    }
    const HudKillStop& stop = job.killStops[(size_t)landedKill];
    bool isMoving = landing.IsActive() || IsPlaybackSeekPending();
    if (!isMoving && onScreen != stop.killer && onScreen != stop.victim) {
        return onScreen;
    }
    return homeRow >= 0 ? homeRow : stop.killer;
}

static const ReviewStepList& StepListFor(HudStepMode mode, const ReviewJob& job, int row, int offset) {
    ReviewStepList& list = stepLists[(int)mode];
    bool isBadShots = mode == HudStepMode::BadShots;
    ReviewStepKey key{row, offset, isBadShots ? job.badShotFileTicks.size() : job.killStops.size()};
    if (list.key != key) {
        list = {key, {}, {}};
        if (!isBadShots) {
            list.stopIndexes = HudStepStops(job.killStops, mode, row);
            for (int stopIndex : list.stopIndexes) {
                list.ticks.push_back(job.killStops[(size_t)stopIndex].kill.tick - offset);
            }
        } else if (row >= 0 && row < (int)job.badShotFileTicks.size()) {
            for (int fileTick : job.badShotFileTicks[(size_t)row]) {
                list.ticks.push_back(fileTick - offset);
            }
        }
    }
    return list;
}

static int LandedIndex(const ReviewStepList& list) {
    for (size_t i = 0; i < list.stopIndexes.size() && landedKill >= 0; i++) {
        if (list.stopIndexes[i] == landedKill) {
            return (int)i;
        }
    }
    return -1;
}

// The bad shot's tick to go to, or the kill's place in the list; -1 for none.
static int StepTarget(HudStepMode mode, const ReviewStepList& list, int tick, int direction) {
    if (mode == HudStepMode::BadShots) {
        return direction > 0 ? HudNextBadShot(list.ticks, tick, landedShotTick)
                             : HudPreviousBadShot(list.ticks, tick, landedShotTick);
    }
    int landed = LandedIndex(list);
    return direction > 0 ? HudNextKill(list.ticks, tick, landed) : HudPreviousKill(list.ticks, tick, landed);
}

static HudSteps StepsOf(HudStepMode mode, const ReviewStepList& list, int tick) {
    HudSteps steps;
    steps.state = HudStepsState::Ready;
    steps.count = (int)list.ticks.size();
    steps.position = mode == HudStepMode::BadShots ? HudBadShotPosition(list.ticks, tick, landedShotTick)
                                                   : HudKillPosition(list.ticks, tick, LandedIndex(list));
    steps.hasPrevious = StepTarget(mode, list, tick, -1) >= 0;
    steps.hasNext = StepTarget(mode, list, tick, 1) >= 0;
    return steps;
}

static constexpr const char* kStepNames[kHudStepModeCount] = {"duel", "kill", "death", "bad shot"};

static void Step(const HudReviewFrame& frame, HudStepMode mode, int direction, int tick, bool isReady, int offset) {
    const HudFrameReading& snapshot = frame.snapshot;
    const ReviewJob* job = reviewJob.get();
    bool isBadShots = mode == HudStepMode::BadShots;
    bool hasSteps = isReady && (isBadShots || job->hasKills);
    const ReviewStepList& list = stepLists[(int)mode];
    int target = hasSteps ? StepTarget(mode, list, tick, direction) : -1;
    if (target < 0) {
        Log("HUD: no %s %s to go to (%s)", direction > 0 ? "next" : "previous", kStepNames[(int)mode],
            hasSteps  ? "none that way"
            : isReady ? "the history file has no kills"
                      : "not indexed or lined up yet");
        return;
    }
    if (isBadShots) {
        LandOnShot(snapshot, target, tick);
        return;
    }
    int stopIndex = list.stopIndexes[(size_t)target];
    const HudKillStop& stop = job->killStops[(size_t)stopIndex];
    if (mode == HudStepMode::Kills) {
        HudLanding landingTarget;
        landingTarget.seekTick = stop.landing.seekTick - offset > 0 ? stop.landing.seekTick - offset : 0;
        landingTarget.pauseTick = stop.landing.pauseTick - offset;
        LandOnKill(snapshot, stopIndex, false, tick, offset, landingTarget);
        homeRow = -1;
        return;
    }
    int row = list.key->row;
    LandOnKill(snapshot, stopIndex, stop.victim == row, tick, offset,
               HudLandingBefore(stop.kill.tick - offset, kHudDuelLeadSeconds, frame.historyFile.TickInterval()));
    homeRow = row;
}

static void UpdateKillerPov(const HudReviewFrame& frame, HudPanelFrame& panel, int tick, bool isReady, int offset) {
    const HudFrameReading& snapshot = frame.snapshot;
    const ReviewJob* job = reviewJob.get();
    bool hasKills = isReady && job != nullptr && job->hasKills;
    int row = snapshot.isValid ? frame.historyFile.FindPlayer(snapshot.steamId, snapshot.controllerIndex) : -1;
    if (row != watchedRow) {
        watchedBeforeRow = watchedRow >= 0 ? watchedRow : watchedBeforeRow;
        watchedRow = row;
    }
    bool isAway = hasKills && AwayRow(job) >= 0;
    int stopIndex = hasKills && !isAway ? HudKillerPovDeath(frame.historyFile.Kills(), job->killStops, watchedRow,
                                                            snapshot.isAlive, watchedBeforeRow, tick + offset)
                                        : -1;
    panel.isKillerPovReady = stopIndex >= 0 || isAway;
    panel.isKillerPovBack = isAway;
    if (isAway) {
        snprintf(panel.homeName, sizeof(panel.homeName), "%s", job->PlayerName(homeRow));
    }
    if (!requestedKillerPov.exchange(false)) {
        return;
    }
    if (isAway) {
        GoHome(*job, tick, "BACK pressed");
        return;
    }
    if (stopIndex < 0) {
        Log("HUD: killer_pov: %s", !hasKills ? "no kills read from the demo yet" : "no death to go back to");
        return;
    }
    const HudKillStop& stop = job->killStops[(size_t)stopIndex];
    float leadSeconds = HudKillerPovSeconds();
    Log("HUD: killer_pov: %s's death, %.1f s before it", job->PlayerName(stop.victim), leadSeconds);
    LandOnKill(snapshot, stopIndex, false, tick, offset,
               HudLandingBefore(stop.kill.tick - offset, leadSeconds, frame.historyFile.TickInterval()));
    homeRow = stop.victim;
}

static void UpdateLandedKill(const HudReviewFrame& frame, HudPanelFrame& panel, int tick, bool isReady, int offset) {
    const ReviewJob* job = reviewJob.get();
    bool hasKills = isReady && job != nullptr && job->hasKills;
    // A seek back home first lands on a keyframe tick before the replay.
    bool isMoving = landing.IsActive() || IsPlaybackSeekPending();
    if (landedKill >= 0 && (!hasKills || landedKill >= (int)job->killStops.size() ||
                            !HudKeepsLandedKill(landedKillLanding, tick, isMoving))) {
        ForgetLandedKill(job);
    }
    if (hasKills && landedKill >= 0) {
        const HudKillStop& stop = job->killStops[(size_t)landedKill];
        const HudFileKill& kill = stop.kill;
        HudFormatKillLine(kill, panel.killLineLeft, sizeof(panel.killLineLeft), panel.killLineRight,
                          sizeof(panel.killLineRight));
        snprintf(panel.killerName, sizeof(panel.killerName), "%s", job->PlayerName(stop.killer));
        snprintf(panel.victimName, sizeof(panel.victimName), "%s", job->PlayerName(stop.victim));
        panel.hasKillLine = true;
        if (isVictimView && stop.shot.fileTick >= 0) {
            UpdateSeenShot(frame, *job, landedKill, tick, offset);
            panel.hasSeenLine = true;
            panel.isSeenKnown = seenShot.isKnown;
            panel.firedSpeed = stop.shot.speed;
            panel.seenSpeed = seenShot.speed;
            panel.seenLatencyTicks = seenShot.latencyTicks;
            panel.hasKillerThreshold = stop.shot.hasThreshold;
            panel.killerThreshold = stop.shot.threshold;
        }
    }
}

void HudUpdateReview(const HudReviewFrame& frame, HudPanelFrame& panel) {
    const HudFrameReading& snapshot = frame.snapshot;
    int tick = snapshot.tick;
    panel.hasKillLine = false;
    panel.hasSeenLine = false;
    panel.isSeenKnown = false;
    HudSteps unready;
    unready.state = frame.historyFilePath.empty() ? HudStepsState::NoFile : HudStepsState::NotReady;
    for (HudSteps& steps : panel.steps) {
        steps = unready;
    }

    if (frame.historyFile.IsOpen() && reviewJob == nullptr) {
        StartReview(frame.historyFilePath);
    }
    bool isIndexed = reviewJob != nullptr && reviewJob->isDone && reviewJob->isOk;
    if (reviewJob != nullptr && reviewJob->isDone && !hasLoggedReview) {
        hasLoggedReview = true;
        size_t total = 0;
        for (const std::vector<int>& ticks : reviewJob->badShotFileTicks) {
            total += ticks.size();
        }
        if (isIndexed) {
            Log("%s in %.0f ms: %zu in the file's %zu players", kHudLogBadShotsIndexed, reviewJob->milliseconds, total,
                reviewJob->badShotFileTicks.size());
            if (reviewJob->hasKills) {
                Log("%s%zu to step through", kHudLogKillsIndexed, reviewJob->killStops.size());
            } else {
                Log("HUD: kills not indexed: the history file has no kill table");
            }
        } else {
            Log("HUD: bad shots not indexed: %s", reviewJob->error.c_str());
        }
    }

    if (!HudKeepsLandedShot(landedShotTick, tick, landing.IsActive())) {
        landedShotTick = -1;
    }

    int offset = 0;
    bool isReady = isIndexed && snapshot.isValid && frame.fileOffset(tick, &offset);
    if (isReady) {
        int row = StepPlayerRow(frame, *reviewJob);
        for (int mode = 0; mode < kHudStepModeCount; mode++) {
            if (mode == (int)HudStepMode::BadShots || reviewJob->hasKills) {
                const ReviewStepList& list = StepListFor((HudStepMode)mode, *reviewJob, row, offset);
                panel.steps[mode] = StepsOf((HudStepMode)mode, list, tick);
            }
        }
    }
    int step = requestedStep.exchange(0);
    if (step != 0) {
        Step(frame, (HudStepMode)(std::abs(step) - 1), step, tick, isReady, offset);
    }
    UpdateKillerPov(frame, panel, tick, isReady, offset);
    UpdateLandedKill(frame, panel, tick, isReady, offset);

    int replayTick = requestedReplayTick.exchange(-1);
    if (replayTick >= 0) {
        LandOnShot(snapshot, replayTick, tick);
    }
    int tickStep = requestedTickStep.exchange(0);
    if (tickStep != 0) {
        StepTick(frame, tick, tickStep);
    }
    UpdateTickStep(snapshot, tick);
    if (UpdateLanding(frame, tick) == HudLandingStep::Pause && AwayRow(reviewJob.get()) >= 0) {
        GoHome(*reviewJob, tick, "the replay is over");
    }
    panel.landedShotTick = landedShotTick >= 0 && !landing.IsActive() && snapshot.isPaused ? landedShotTick : -1;
}

void HudRequestStep(HudStepMode mode, int direction) { requestedStep = ((int)mode + 1) * (direction > 0 ? 1 : -1); }

void HudRequestTickStep(int direction) { requestedTickStep = direction > 0 ? 1 : -1; }

void HudRequestShotReplay(int demoTick) { requestedReplayTick = demoTick; }

void HudRequestKillerPov() { requestedKillerPov = true; }

void HudReviewOnDemoStop() {
    landedShotTick = -1;
    landing.Stop();
    tickStepper.Reset();
    for (ReviewStepList& list : stepLists) {
        list = {};
    }
    landedKill = -1;
    isVictimView = false;
    seenShot = {};
    homeRow = -1;
    watchedRow = -1;
    watchedBeforeRow = -1;
}
