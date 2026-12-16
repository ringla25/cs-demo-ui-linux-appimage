#include "hud_state.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "buttons_overlay.h"
#include "convars.h"
#include "entity2/entityidentity.h"
#include "entity_system.h"
#include "hud_contract.h"
#include "hud_convars.h"
#include "hud_csv.h"
#include "hud_dev.h"
#include "hud_events.h"
#include "hud_fields.h"
#include "hud_fire_bullets.h"
#include "hud_game_read.h"
#include "hud_game_shot.h"
#include "hud_history_file.h"
#include "hud_history_store.h"
#include "hud_hits.h"
#include "hud_keys.h"
#include "hud_live_shot.h"
#include "hud_memory_probe.h"
#include "hud_panel_frame.h"
#include "hud_panel_model.h"
#include "hud_playback.h"
#include "hud_player_clock.h"
#include "hud_player_key.h"
#include "hud_review.h"
#include "hud_shots.h"
#include "hud_speed_history.h"
#include "hud_tally.h"
#include "hud_ticks.h"
#include "hud_weapon.h"
#include "log.h"
#include "memory.h"
#include "player_controllers.h"
#include "plugin.h"
#include "schema.h"
#include "win_files.h"

static HudFrameReading snapshot;
static HudVelocityTracker velocityTracker;
static bool wasPlayingDemo = false;
static bool hasCheckedDefaultVisibility = false;
static int lastFrameTick = -1;
static HudPauseTick pauseTick;
static bool hasLoggedPauseStepBack = false;
static bool wasPausedLastFrame = false;
static HudResumeSpeed resumeSpeed;
static float tickInterval = kHudDefaultTickInterval;
static int shownTick = -1;
static int lastNetworkOtherTick = -1;
static HudPanelFrame panelFrame;
static HudTickClock tickClock;
static int panelTick = -1;
static uint64_t historySteamId = 0;
static int historyPawnIndex = 0;
static HudShotDetector shotDetector;
static HudShotTracker shotTracker;
static HudHitDetector hitDetector;
static int pendingShots = 0;
static float pendingShotTime = -1.f;
static float pendingShotSimulationTime = -1.f;
static float frameShotTime = -1.f;
static float frameShotSimulationTime = -1.f;
static int networkUpdates = 0;
static int stateTickSteps[4] = {};
static int lastStateTick = -1;
static int heldShots = 0;
static int heldShotsTick = -1;
static float heldShotTime = -1.f;
static float heldShotSimulationTime = -1.f;

static HudFirstShotTally firstShotTally;
static HudSteadyLead steadyLead;

static int TallyTick(int shotTick, int fallback) {
    return shotTick >= 0 && steadyLead.Has() ? shotTick - steadyLead.Value() : fallback;
}
struct OtherPlayer {
    HudShotDetector detector;
    uint32_t weapon = 0;
    int weaponMode = -1;
    int isScoped = -1;
    HudStateHistory states;
    bool isSpectated = false;
};
static std::vector<HudRecoveryClock> otherClocks(maxPlayerSlots);
static std::vector<bool> otherClockDead(maxPlayerSlots, false);

constexpr int kMaxShotTicksBehind = 64;

struct LateShot {
    int ticksBefore;
    int tick;
    HudShotVerdict verdict;
    int shots;
    float speed;
    float threshold;
    bool isTickRead;
    float lastShotTime;
    float simulationTime;
    bool hasGame = false;
    HudShotGame game;
    HudFactsSource factsSource = HudFactsSource::Live;
    uint16_t itemDef = 0;
    int weaponMode = 0;
};
static std::vector<LateShot> pendingLateShots;
static std::vector<LateShot> pendingRecordOnly;
static std::vector<LateShot> frameLateShots;
static std::vector<LateShot> heldLateShots;
static HudStateHistory spectatedStates;
static int spectatedStatePawnIndex = 0;
struct QueuedShot {
    int shots;
    float lastShotTime;
    int tick;
    int first;
    int last;
};
static std::vector<QueuedShot> queuedShots;
static int previousReadingTick = -1;
static int previousReadingPawnIndex = 0;
static uint32_t previousReadingWeapon = 0;
static bool pendingSpectatedGap = false;
static bool frameSpectatedGap = false;
static int lastGapShownTick = -1;

static std::vector<OtherPlayer> otherPlayers(maxPlayerSlots);

// On the heap: MSVC put a large static in read-only data (finding 12).
static HudFireBulletsStore& fireBullets = *new HudFireBulletsStore();
static HudReadTicks readTicks;
static std::vector<HudGameTicks> gameTicks(maxPlayerSlots);
static int fireBulletsRead = 0;
static int fireBulletsUnreadable = 0;
static bool hasLoggedFireBullets = false;
static int rowShotsJudged = 0;
static int rowShotsJoined = 0;
static int rowShotsByRecord = 0;
static int tallyShotsJudged = 0;
static int tallyShotsJoined = 0;
static int tallyShotsByRecord = 0;
static int recoveringShots = 0;
static int recordOnlyShots = 0;
static int recordOnlyDying = 0;
static int loggedRecordOnly = 0;

void HudOnFireBulletsMessage(const void* engineMessage) {
    std::string bytes;
    if (!HudEngineMessageBytes(engineMessage, &bytes)) {
        return;
    }
    HudFireBullets record;
    if (!HudDecodeFireBullets((const uint8_t*)bytes.data(), bytes.size(), &record)) {
        if (fireBulletsUnreadable++ == 0) {
            Log("HUD: a FireBullets record didn't decode (%zu bytes)", bytes.size());
        }
        return;
    }
    fireBulletsRead++;
    fireBullets.Add(record);
    if (!hasLoggedFireBullets) {
        hasLoggedFireBullets = true;
        Log("HUD: first FireBullets record: tick %d, pawn %d, item %u, mode %u, inaccuracy %.7f, spread %.7f, recoil "
            "index %.3f, %s",
            record.tick, HudFireBulletsEntityIndex(record.player), record.itemDef, record.mode,
            record.values.inaccuracy, record.values.spread, record.values.recoilIndex,
            record.values.hasExtra ? "with Extra" : "no Extra");
    }
}

static HudHistoryFile historyFile;
static HudAlignment historyAlignment;
static int factsFromFile = 0;
static int factsFromExtra = 0;
static int factsLive = 0;

static void WithHistoryFile(uint64_t steamId, int controllerIndex, HudLiveShot* shot) {
    if (!historyFile.IsOpen() || !historyAlignment.isLinedUp || !historyFile.HasShotTable()) {
        return;
    }
    shot->fileRow = historyFile.FindPlayer(steamId, controllerIndex);
    shot->file = shot->fileRow >= 0 ? &historyFile : nullptr;
    shot->fileOffset = historyAlignment.shownOffset;
}

static void CountFacts(HudFactsSource source) {
    factsFromFile += source == HudFactsSource::File ? 1 : 0;
    factsFromExtra += source == HudFactsSource::Extra ? 1 : 0;
    factsLive += source == HudFactsSource::Live ? 1 : 0;
}

static HudShotGame JudgeShot(int slot, int pawnIndex, uint16_t gun, int shotTick, float lastShotTime, uint64_t steamId,
                             int controllerIndex, HudFactsSource* source) {
    HudLiveShot shot;
    shot.weapon = gun != 0 ? FindHudWeapon(gun) : nullptr;
    shot.shotTick = shotTick;
    shot.ticks = slot >= 0 && slot < maxPlayerSlots ? &gameTicks[(size_t)slot] : nullptr;
    int expected = lastShotTime >= 0.f ? HudFireBulletsTickOf(lastShotTime, tickInterval) : shotTick - 1;
    shot.record = shotTick >= 0 && pawnIndex > 0 ? fireBullets.Find(pawnIndex, gun, expected, 1) : nullptr;
    WithHistoryFile(steamId, controllerIndex, &shot);
    HudLiveJudgement judgement = HudJudgeLiveShot(shot, tickInterval);
    *source = judgement.source;
    CountFacts(judgement.source);
    return judgement.game;
}

static HudShotLimit lastTickLimit;
static int lastTickLimitTick = -1;
static HudRecoveryInput lastTickRecovery;
static HudRound gameRound;
static bool isNetworkedVelocityTrusted = false;

struct PendingOtherShot {
    uint64_t player;
    HudShotRow row;
    HudShotVerdict verdict;
    int ticksBefore = 0;
    int shotTick = -1;
    HudBurstStart start = HudBurstStart::Unknown;
    int windowTicks = kHudFallbackBurstGapTicks;
};
static std::vector<PendingOtherShot> pendingOtherShots;
static int otherShotsFrameTick = -1;

static void NoteTallyShot(PendingOtherShot& pending, const HudJudgedShot& judged, const HudShotGame& game) {
    pending.verdict = judged.verdict;
    pending.row.verdict = HudShotVerdictName(judged.verdict);
    pending.row.verdictSource = HudVerdictSourceName(game.isJudged);
    pending.row.cause = HudFreshCauseName(judged.freshCause);
    tallyShotsJudged++;
    tallyShotsJoined += game.hasRecord ? 1 : 0;
    tallyShotsByRecord += game.isJudged ? 1 : 0;
    recoveringShots += judged.verdict == HudShotVerdict::Recovering ? 1 : 0;
}

static HudRetention* retention = NULL;
static uint32_t retentionPass = 1;
static bool isGraphRestorePending = true;
static bool wasGraphRestoredThisFrame = false;
static int historyFilePollFrames = 0;
static bool hasReadHistoryFilePath = false;
static std::wstring historyFilePath;
static std::string historyFileError;
static int historyAlignmentTick = -1;
static bool hasLoggedAlignmentFailure = false;
static void RequestGraphRestore() {
    retentionPass++;
    isGraphRestorePending = true;
}

static bool hasLoggedUnreadablePlayers = false;

static void ApplyWeapon(const HudPawnReading& reading) {
    snapshot.weaponDefinitionIndex = reading.weaponDefinitionIndex;
    snapshot.weaponItemDef = reading.weapon != NULL ? reading.weapon->itemDefinitionIndex : 0;
    snapshot.weaponMode = reading.weaponMode;
    snapshot.hasAccuracyPenalty = reading.hasAccuracyPenalty;
    snapshot.accuracyPenalty = reading.accuracyPenalty;
    snapshot.isWeaponKnown = reading.weapon != NULL;
    snapshot.weaponClassName = reading.weapon != NULL ? reading.weapon->className : reading.designerName;
    snapshot.weaponCategory = reading.weapon != NULL ? reading.weapon->category : HudWeaponCategory::Other;
    snapshot.hasScopedSpeed =
        reading.weapon != NULL && reading.weapon->maxSpeedScoped != reading.weapon->maxSpeedUnscoped;
    HudWeaponLimit limit = HudLimitOf(reading);
    snapshot.modeIndex = limit.modeIndex;
    snapshot.maxSpeed = limit.maxSpeed;
    snapshot.threshold = limit.threshold;
    snapshot.showsThreshold = limit.showsThreshold;
}

static bool UpdateSpectated(uint8_t* entitySystem, int tick) {
    SpectatedPlayer spectated;
    if (!GetSpectatedPlayer(&spectated)) {
        return false;
    }

    CEntityIdentity* controller = FindPlayerController(spectated.controllerEntityIndex, spectated.steamId);
    HudPawnReading reading;
    if (controller == NULL || !HudReadPawn(entitySystem, controller, &reading)) {
        return false;
    }

    snapshot.steamId = spectated.steamId;
    snapshot.controllerIndex = spectated.controllerEntityIndex;
    snapshot.pawnIndex = reading.pawnIndex;
    snapshot.isAlive = reading.isAlive;
    memcpy(snapshot.position, reading.position, sizeof(snapshot.position));
    snapshot.isNetworkPosition = reading.isNetworkPosition;
    snapshot.hasSimulationTime = reading.hasSimulationTime;
    snapshot.simulationTime = reading.simulationTime;
    snapshot.interpolationFrame = reading.interpolationFrame;
    snapshot.hasServerVelocity = reading.hasServerVelocity;
    memcpy(snapshot.serverVelocity, reading.serverVelocity, sizeof(snapshot.serverVelocity));
    snapshot.hasClientVelocity = reading.hasClientVelocity;
    memcpy(snapshot.clientVelocity, reading.clientVelocity, sizeof(snapshot.clientVelocity));
    snapshot.hasAbsVelocity = reading.hasAbsVelocity;
    memcpy(snapshot.absVelocity, reading.absVelocity, sizeof(snapshot.absVelocity));
    snapshot.isScoped = reading.isScoped;
    snapshot.hasVelocityModifier = reading.hasVelocityModifier;
    snapshot.velocityModifier = reading.velocityModifier;
    snapshot.velocityModifierTick = reading.velocityModifierTick;
    snapshot.isOnGround = reading.isOnGround;
    snapshot.isCrouched = reading.isCrouched;

    HudVelocityInput input;
    input.tick = tick;
    input.pawnIndex = reading.pawnIndex;
    input.isAlive = reading.isAlive;
    input.x = reading.position[0];
    input.y = reading.position[1];
    input.z = reading.position[2];
    input.hasInterpolationFrame = reading.interpolationFrame != -1;
    input.interpolationFrame = (uint8_t)(reading.interpolationFrame & 0xff);
    input.hasNetworkedVelocity = reading.hasServerVelocity && !HudIsDeltaForced();
    input.networkedX = reading.serverVelocity[0];
    input.networkedY = reading.serverVelocity[1];
    input.networkedZ = reading.serverVelocity[2];
    snapshot.velocity = velocityTracker.Update(input);
    HudLogRawVelocityOnce(reading.pawn, snapshot.velocity.deltaSpeed);

    ApplyWeapon(reading);

    int playerSlot = spectated.controllerEntityIndex - 1;
    if (!HudReadShownTick(entitySystem, reading.pawnIndex, reading, tickInterval, &shownTick,
                          &snapshot.isKeysTickOwn)) {
        shownTick = -1;
    }
    snapshot.keysTick = shownTick;
    snapshot.networkTick = lastNetworkOtherTick;
    // TrueView runs the ground state ahead too, but not the networked velocity, which is vertical only in the air.
    bool isStateAhead = HudIsStateAhead();
    if (isStateAhead && snapshot.isOnGround != -1 && reading.hasServerVelocity && isNetworkedVelocityTrusted) {
        snapshot.isOnGround = reading.serverVelocity[2] == 0.f ? 1 : 0;
    }
    snapshot.hasButtons = HudKeysShown(playerSlot, shownTick, &snapshot.buttons);
    if (!snapshot.hasButtons) {
        snapshot.buttons = 0;
    }
    snapshot.latencyTicks = -1.f;
    if (shownTick != -1 && !HudLatencyAt(playerSlot, shownTick, &snapshot.latencyTicks)) {
        snapshot.latencyTicks = -1.f;
    }

    return true;
}

static void ProbeAllPlayers(uint8_t* entitySystem, int tick) {
    if (!HudCsvTakeProbeTick(tick)) {
        return;
    }

    PlayerController controllers[maxPlayerSlots];
    int count = ListPlayerControllers(controllers, maxPlayerSlots);
    for (int i = 0; i < count; i++) {
        const PlayerController& controller = controllers[i];
        if (controller.isHltv || !controller.isAlive) {
            continue;
        }

        CEntityIdentity* identity = FindPlayerController(controller.entityIndex, controller.steamId);
        HudPawnReading reading;
        if (identity == NULL || !HudReadPawn(entitySystem, identity, &reading) || !reading.isAlive) {
            continue;
        }

        HudProbeRow row;
        row.tick = tick;
        row.steamId = controller.steamId;
        row.pawnIndex = reading.pawnIndex;
        memcpy(row.position, reading.position, sizeof(row.position));
        row.hasServerVelocity = reading.hasServerVelocity;
        memcpy(row.serverVelocity, reading.serverVelocity, sizeof(row.serverVelocity));
        row.interpolationFrame = reading.interpolationFrame;
        row.weaponClassName = reading.weapon != NULL ? reading.weapon->className : reading.designerName;
        row.weaponMode = reading.weaponMode;
        row.isScoped = reading.isScoped;
        row.hasSimulationTime = reading.hasSimulationTime;
        row.simulationTime = reading.simulationTime;
        int playerSlot = controller.entityIndex - 1;
        row.hasButtons = HudKeysShown(playerSlot, shownTick, &row.buttons);
        HudCsvWriteProbeRow(row);
    }
}

static void ShowPanelUnlessHidden() {
    if (hasCheckedDefaultVisibility) {
        return;
    }
    hasCheckedDefaultVisibility = true;
    if (HudIsPanelHiddenInSettings() || IsButtonsOverlayVisible()) {
        return;
    }

    CachedConVar convar = {"csdm_buttons_overlay"};
    if (!WriteConVarBool(convar, true)) {
        SetButtonsOverlayVisible(true);
    }
    Log("HUD: panel shown by default");
}

static bool KeepSlowMotionOnResume(ISource2EngineToClient* engine) {
    float keep = resumeSpeed.Update(snapshot.isPaused, snapshot.timeScale, snapshot.isSkipping);
    if (keep <= 0.f) {
        return false;
    }

    char command[48];
    snprintf(command, sizeof(command), "demo_timescale %g", keep);
    engine->ExecuteClientCmd(0, command, true);
    Log("HUD: resumed at 1x from a pause in slow motion, speed set back to %gx", keep);
    return true;
}

static void LogPauseChanges(int readTick, int tick) {
    if (snapshot.isPaused != wasPausedLastFrame) {
        wasPausedLastFrame = snapshot.isPaused;
        hasLoggedPauseStepBack = false;
        Log("HUD: %s at tick %d, %gx", snapshot.isPaused ? "paused" : "resumed", readTick, snapshot.timeScale);
    }
    if (tick != readTick && !hasLoggedPauseStepBack) {
        hasLoggedPauseStepBack = true;
        Log("HUD: %s frame read tick %d, kept tick %d (not a seek)", snapshot.isPaused ? "paused" : "resumed", readTick,
            tick);
    }
}

static bool wasSeekThisFrame = false;

static void ForgetShotsInFlight() {
    panelFrame.history.Clear();
    RequestGraphRestore();
    shotTracker.Clear();
    pendingShots = 0;
    pendingOtherShots.clear();
    pendingLateShots.clear();
    heldLateShots.clear();
    spectatedStates.Clear();
    queuedShots.clear();
    HudClearStateAhead();
    for (OtherPlayer& other : otherPlayers) {
        other.states.Clear();
    }
    for (HudRecoveryClock& clock : otherClocks) {
        clock.Clear();
    }
    pendingRecordOnly.clear();
    readTicks.Clear();
    fireBullets.SetWatchedFrom(INT_MAX);
    firstShotTally.Break();
    steadyLead.Clear();
    lastGapShownTick = -1;
}

static void HandleSeek(int tick) {
    bool isSeek = lastFrameTick >= 0 && (tick < lastFrameTick || tick - lastFrameTick > kHudMaxTickJump);
    lastFrameTick = tick;
    wasSeekThisFrame = isSeek;
    if (!isSeek) {
        return;
    }
    ForgetShotsInFlight();
    Log("HUD: seek to tick %d", tick);
}

static HudTickRecord* LiveRecord(int recordTick) {
    if (recordTick < 0 || snapshot.isSkipping) {
        return NULL;
    }
    if (retention == NULL) {
        retention = new HudRetention();
    }
    return &retention->Live(recordTick, HudPlayerKey(snapshot.steamId, snapshot.controllerIndex), snapshot.pawnIndex,
                            retentionPass);
}

static HudTickRecord* RetainSample(int sampleTick) {
    const HudHistorySample* sample = panelFrame.history.At(sampleTick);
    HudTickRecord* record = sample != NULL ? LiveRecord(sampleTick) : NULL;
    if (record != NULL) {
        record->hasSample = true;
        record->sample = *sample;
    }
    return record;
}

static void ApplyCall(int recordTick, const HudTrackerCall& call) {
    shotTracker.Apply(call);
    HudTickRecord* record = LiveRecord(recordTick);
    if (record != NULL) {
        HudRecordCall(record, call);
    }
}

static bool HistoryFileOffset(int tick, int* offset, int* lead) {
    if (!historyFile.IsOpen() || !historyAlignment.isLinedUp || retention == NULL) {
        return false;
    }
    if (!HudShownLead(*retention, snapshot.timeScale, lead)) {
        if (shownTick < 0) {
            return false;
        }
        *lead = shownTick - tick;
    }
    *offset = *lead + historyAlignment.shownOffset;
    return true;
}
static void RestoreGraph(int tick) {
    auto start = std::chrono::steady_clock::now();
    HudRestoreRequest request;
    request.tick = tick;
    request.player = HudPlayerKey(snapshot.steamId, snapshot.controllerIndex);
    request.pawnIndex = snapshot.pawnIndex;
    request.retention = retention;
    int offset = 0;
    int lead = 0;
    if (HistoryFileOffset(tick, &offset, &lead)) {
        request.file = &historyFile;
        request.fileOffset = offset;
    }
    HudRestoreResult result = HudRestoreGraph(request, &panelFrame.history, &shotTracker);
    wasGraphRestoredThisFrame = true;
    if (HudCsvIsEnabled()) {
        HudCsvWriteGraphDump("restore", tick - 1, snapshot.steamId, panelFrame.history, shotTracker);
    }
    if (result.hasLast && result.last.sample.isDrawn) {
        panelTick = tick - 1;
        panelFrame.speed = result.last.sample.speed;
        lastTickLimit = result.last.limit;
        lastTickLimitTick = tick - 1;
        lastTickRecovery = HudRecoveryInput();
    }
    double microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    if (result.liveTicks + result.fileTicks > 0) {
        Log("HUD: graph restored at tick %d (%gx): %d ticks kept from watching, %d from the history file (file tick = "
            "demo tick %+d, shown %+d ahead), from tick %d, %d shot markers, %.0f us",
            tick, snapshot.timeScale, result.liveTicks, result.fileTicks, offset, lead, result.firstTick, result.shots,
            microseconds);
    } else {
        Log("HUD: graph starts at tick %d: nothing known before it%s", tick,
            historyFile.IsOpen() && request.file == NULL ? " (history file not lined up yet)" : "");
    }
}

static void UpdateHistoryFile(int tick) {
    if (!hasReadHistoryFilePath) {
        hasReadHistoryFilePath = true;
        historyFilePath = GetEnv(Widen(kHudEnvHistoryFile).c_str());
        if (!historyFilePath.empty()) {
            Log("HUD: history file expected at %s", Narrow(historyFilePath).c_str());
        }
    }
    if (historyFilePath.empty()) {
        return;
    }
    if (!historyFile.IsOpen()) {
        if (++historyFilePollFrames < 64) {
            return;
        }
        historyFilePollFrames = 0;
        std::string error;
        if (!historyFile.Open(HudPathArg(historyFilePath), &error)) {
            if (error != historyFileError && error != HudHistoryFile::kNotOpened) {
                Log("HUD: history file not used: %s", error.c_str());
            }
            historyFileError = error;
            return;
        }
        const char* shotsFrom = historyFile.HasShotTable()                                    ? "FireBullets"
                                : (historyFile.Flags() & kHudHistoryShotsFromGameEvents) != 0 ? "game event"
                                                                                              : "last shot time";
        Log("HUD: history file loaded: %s, %d players, ticks %d to %d, %s shots", historyFile.MapName().c_str(),
            historyFile.PlayerCount(), historyFile.FirstTick(), historyFile.LastTick(), shotsFrom);
        historyAlignmentTick = -1;
    }

    if (historyAlignment.isLinedUp || snapshot.isSkipping || snapshot.isPaused || retention == NULL ||
        (historyAlignmentTick != -1 && tick >= historyAlignmentTick && tick - historyAlignmentTick < 64)) {
        return;
    }
    historyAlignmentTick = tick;
    historyAlignment = HudAlignHistoryFile(*retention, historyFile);
    if (historyAlignment.isLinedUp) {
        Log("HUD: history file lines up at shown tick %+d: %d of %d moving ticks match within %g u/s, %d bit for bit; "
            "next best offset %d",
            historyAlignment.shownOffset, historyAlignment.matched, historyAlignment.compared, kHudAlignTolerance,
            historyAlignment.exact, historyAlignment.secondBest);
        isGraphRestorePending = true;
    } else if (historyAlignment.compared >= 4 * kHudAlignMinTicks && !hasLoggedAlignmentFailure) {
        hasLoggedAlignmentFailure = true;
        Log("HUD: history file doesn't line up with this demo: at best shown tick %+d, %d of %d moving ticks match",
            historyAlignment.shownOffset, historyAlignment.matched, historyAlignment.compared);
    }
}
static bool FileOffset(int tick, int* offset) {
    int lead = 0;
    return HistoryFileOffset(tick, offset, &lead);
}

static bool IsShownTickFromSnapshots();

static bool ShownLead(int tick, int* lead) {
    if (retention != NULL && HudShownLead(*retention, snapshot.timeScale, lead)) {
        return true;
    }
    if (shownTick < 0 || !IsShownTickFromSnapshots()) {
        return false;
    }
    *lead = shownTick - tick;
    return true;
}

static HudReviewFrame ReviewFrame() {
    return {snapshot, wasSeekThisFrame, historyFilePath, historyFile, FileOffset, ShownLead};
}

static HudPlayerClock playerClock;
static HudFileFollower& fileFollower = *new HudFileFollower();
static HudPanelFrame& playerClockPanel = *new HudPanelFrame();
static uint64_t fileFollowerPlayer = 0;
static int fileFollowerPawnIndex = 0;
static bool wasOnPlayerClock = false;
static HudTickClock fileFollowerClock;
static double frameNowSeconds = 0.0;

static void NotePlayerClock() {
    int simulationTick =
        snapshot.isValid && snapshot.hasSimulationTime ? HudSimulationTick(snapshot.simulationTime, tickInterval) : -1;
    playerClock.Update(HudPlayerKey(snapshot.steamId, snapshot.controllerIndex), snapshot.pawnIndex,
                       snapshot.isValid && snapshot.isAlive, snapshot.isSkipping, snapshot.isValid ? shownTick : -1,
                       simulationTick);
    snapshot.playerTick = playerClock.Tick();
}

static bool IsShownTickFromSnapshots() { return !(snapshot.isKeysTickOwn && playerClock.HasRunAhead()); }

static const HudPanelFrame& PlayerClockFrame(int tick) {
    snapshot.panelTick = -1;
    uint64_t player = HudPlayerKey(snapshot.steamId, snapshot.controllerIndex);
    int offset = 0;
    int lead = 0;
    bool canFollow = snapshot.isValid && snapshot.isAlive && !snapshot.isSkipping && playerClock.HasRunAhead() &&
                     playerClock.Tick() >= 0 && HistoryFileOffset(tick, &offset, &lead);
    if (player != fileFollowerPlayer || snapshot.pawnIndex != fileFollowerPawnIndex) {
        fileFollower.Clear();
        fileFollowerPlayer = player;
        fileFollowerPawnIndex = snapshot.pawnIndex;
    }
    bool isOnPlayerClock = canFollow && fileFollower.Follow(historyFile, offset, player, playerClock.Tick() - lead);
    if (isOnPlayerClock != wasOnPlayerClock) {
        wasOnPlayerClock = isOnPlayerClock;
        Log("HUD: panel %s at tick %d (player's tick %d, %d past the tick shown)",
            isOnPlayerClock ? "follows the history file on the player's clock" : "back on the tick shown", tick,
            playerClock.Tick(), playerClock.Lead());
    }
    if (!isOnPlayerClock) {
        fileFollower.Clear();
        panelFrame.latencyTicks = snapshot.latencyTicks;
        return panelFrame;
    }

    const HudFileRecord& state = fileFollower.State();
    const HudTickRecord& record = fileFollower.Record();
    playerClockPanel = panelFrame;
    playerClockPanel.history = fileFollower.History();
    playerClockPanel.shots = fileFollower.Tracker();
    playerClockPanel.speed = record.sample.speed;
    const HudHistorySample* before = playerClockPanel.history.At(fileFollower.Tick() - 1);
    playerClockPanel.previousSpeed = before != nullptr ? before->speed : record.sample.speed;
    const HudWeapon* weapon = state.itemDef != 0 ? FindHudWeapon(state.itemDef) : nullptr;
    HudWeaponLimit limit = HudWeaponLimitOf(weapon, state.weaponMode, state.isScoped);
    playerClockPanel.showsThreshold = limit.showsThreshold;
    playerClockPanel.maxSpeed = limit.maxSpeed;
    playerClockPanel.threshold = limit.threshold;
    playerClockPanel.isScoped = state.isScoped == 1;
    if (weapon != nullptr) {
        snprintf(playerClockPanel.weaponName, sizeof(playerClockPanel.weaponName), "%s",
                 HudWeaponDisplayName(weapon->className));
    }
    playerClockPanel.tickFraction =
        fileFollowerClock.Update(fileFollower.Tick(), snapshot.isPaused, snapshot.isSkipping ? 1.f : snapshot.timeScale,
                                 frameNowSeconds, tickInterval);
    playerClockPanel.hasButtons = state.hasButtons;
    playerClockPanel.buttons = state.hasButtons ? state.buttons : 0;
    playerClockPanel.isOnGround = playerClockPanel.isLimitUnknown ? -1 : record.sample.isOnGround;
    playerClockPanel.velocityModifier =
        state.modifier >= 0.f ? (state.modifier < 1.f ? state.modifier : 1.f)
                              : hitDetector.ModifierAt(fileFollower.Tick(), fileFollower.Tick() + lead, tickInterval);

    if (!HudLatencyAt(snapshot.controllerIndex - 1, playerClock.Tick(), &snapshot.latencyTicks)) {
        snapshot.latencyTicks = -1.f;
    }
    playerClockPanel.latencyTicks = snapshot.latencyTicks;

    snapshot.panelTick = fileFollower.Tick();
    snapshot.panelSpeed = playerClockPanel.speed;
    snapshot.panelPreviousSpeed = playerClockPanel.previousSpeed;
    snapshot.panelFraction = playerClockPanel.tickFraction;
    snapshot.panelModifier = playerClockPanel.velocityModifier;
    snapshot.panelButtons = playerClockPanel.buttons;
    snapshot.panelOnGround = playerClockPanel.isOnGround;
    const HudBurst& burst = playerClockPanel.shots.LatestBurst();
    snapshot.panelBurstTick = burst.hasShot ? burst.tick : -1;
    snapshot.panelBurstVerdict = burst.verdict;
    return playerClockPanel;
}

static int lastGraphDumpTick = -1;

static void DumpGraph(int tick) {
    if (!HudCsvIsEnabled()) {
        return;
    }
    bool isAsked = tick != lastGraphDumpTick && HudIsGraphDumpTick(tick);
    if (!wasGraphRestoredThisFrame && !isAsked) {
        return;
    }
    lastGraphDumpTick = tick;
    HudCsvWriteGraphDump(wasGraphRestoredThisFrame ? "after-restore" : "tick", tick, snapshot.steamId,
                         panelFrame.history, panelFrame.shots);
}

static void NoteShownForLogs() {
    const HudBurst& shot = shotTracker.LatestBurst();
    snapshot.burstTick = shot.hasShot ? shot.tick : -1;
    snapshot.burstVerdict = shot.verdict;
    snapshot.timingTicks = HudTimingTicks(shot);
    snapshot.isBurstStopFromHit = shot.hasShot && shot.isStopFromHit;
    HudFormatShotTiming(shot, panelFrame.tickInterval, snapshot.timingText, sizeof(snapshot.timingText));
    snapshot.previousSpeed = panelFrame.previousSpeed;
    snapshot.tickFraction = panelFrame.tickFraction;
    snapshot.drawnSpeed = HudDrawnSpeed(panelFrame.previousSpeed, panelFrame.speed, panelFrame.tickFraction);
    snapshot.liveState = HudLiveStateFor(panelFrame.hasPlayer, panelFrame.showsThreshold, panelFrame.isOnGround,
                                         snapshot.drawnSpeed, panelFrame.threshold);
    HudFormatLimitDistance(snapshot.liveState, snapshot.drawnSpeed, panelFrame.threshold, panelFrame.isLimitUnknown,
                           snapshot.distanceText, sizeof(snapshot.distanceText));
}

static void NoteRowShot(uint64_t player, const HudJudgedShot& judged, bool hasRecord, int tallyTick, int windowTicks,
                        HudFactsSource facts, HudShotRow row) {
    rowShotsJudged++;
    rowShotsJoined += hasRecord ? 1 : 0;
    rowShotsByRecord += judged.isFromRecord ? 1 : 0;
    recoveringShots += judged.verdict == HudShotVerdict::Recovering ? 1 : 0;
    HudTallyResult record = firstShotTally.Record(player, tallyTick, gameRound.number, judged.verdict, true,
                                                  shotTracker.LastShotStart(), windowTicks);
    row.tick = tallyTick;
    row.steamId = snapshot.steamId;
    row.round = gameRound.number;
    row.verdict = HudShotVerdictName(judged.verdict);
    row.verdictSource = HudVerdictSourceName(judged.isFromRecord);
    row.cause = HudFreshCauseName(judged.freshCause);
    row.facts = HudFactsSourceName(facts);
    row.record = HudTallyRecordName(record);
    HudCsvWriteShotRow(row);
}

static void PublishPanel(int tick) {
    panelFrame.hasPlayer = snapshot.isValid;
    panelFrame.isAlive = snapshot.isAlive;
    panelFrame.arePlayersUnreadable = !snapshot.isValid && hasLoggedUnreadablePlayers;
    wasGraphRestoredThisFrame = false;
    if (!snapshot.isValid) {
        panelFrame.history.Clear();
        shotTracker.Clear();
        panelFrame.shots.Clear();
        heldShots = 0;
        historySteamId = 0;
        if (!isGraphRestorePending) {
            RequestGraphRestore();
        }
        HudPublishPanelFrame(panelFrame);
        return;
    }

    if (snapshot.steamId != historySteamId || snapshot.pawnIndex != historyPawnIndex) {
        panelFrame.history.Clear();
        shotTracker.Clear();
        heldShots = 0;
        heldLateShots.clear();
        frameLateShots.clear();
        frameSpectatedGap = false;
        lastTickLimitTick = -1;
        historySteamId = snapshot.steamId;
        historyPawnIndex = snapshot.pawnIndex;
        panelTick = -1;
        RequestGraphRestore();
    }
    if (isGraphRestorePending && !snapshot.isSkipping) {
        isGraphRestorePending = false;
        RestoreGraph(tick);
    }

    // Shots on a frame repeating its tick came with the next tick's network update.
    bool isRepeatFrame = tick == panelTick;
    int shots = snapshot.shots;
    float shotTime = snapshot.shots > 0 ? frameShotTime : -1.f;
    float shotSimulationTime = snapshot.shots > 0 ? frameShotSimulationTime : -1.f;
    if (heldShots > 0 && tick > heldShotsTick && tick - heldShotsTick <= kHudMaxShotUpdateTicks) {
        shots += heldShots;
        heldShots = 0;
        if (snapshot.shots <= 0) {
            shotTime = heldShotTime;
            shotSimulationTime = heldShotSimulationTime;
        }
    } else if (heldShots > 0 && tick != heldShotsTick) {
        heldShots = 0;
    }
    if (shots > 0 && tick == panelTick) {
        heldShots += shots;
        heldShotsTick = tick;
        heldShotTime = shotTime;
        heldShotSimulationTime = shotSimulationTime;
        shots = 0;
    }
    snapshot.shotsTaken = shots;
    snapshot.isRepeatFrame = isRepeatFrame;

    if (panelTick >= 0 && tick > panelTick + 1 && tick - panelTick <= kHudMaxTickJump && !snapshot.isSkipping) {
        int playerSlot = snapshot.controllerIndex - 1;
        for (int undrawn = panelTick + 1; undrawn < tick; undrawn++) {
            int keysTick = snapshot.keysTick != -1 ? snapshot.keysTick - (tick - undrawn) : -1;
            uint64_t buttons = 0;
            bool hasButtons = keysTick != -1 && HudKeysAt(playerSlot, keysTick, &buttons);
            if (!hasButtons) {
                buttons = 0;
            }
            panelFrame.history.PushUndrawn(undrawn, buttons, hasButtons);
            RetainSample(undrawn);
            HudCsvWriteUndrawnRow(undrawn, snapshot.steamId, keysTick, hasButtons, buttons);
        }
    }

    const HudFieldStatus& fieldStatus = HudReadFieldStatus();
    HudFormatFieldsOff(fieldStatus, !fieldStatus.hasNetworkedSpeed || HudIsDeltaForced(), panelFrame.fieldsOff,
                       sizeof(panelFrame.fieldsOff));
    bool showsThreshold = snapshot.isWeaponKnown && snapshot.showsThreshold;
    panelFrame.isLimitUnknown = showsThreshold && HudIsLimitUnknown(fieldStatus, snapshot.hasScopedSpeed);
    panelFrame.areShotsOff = !fieldStatus.hasShots;
    int judgedGround = panelFrame.isLimitUnknown ? -1 : snapshot.isOnGround;
    snapshot.isHit = hitDetector.Update(tick, snapshot.pawnIndex, snapshot.isAlive, snapshot.hasVelocityModifier,
                                        snapshot.velocityModifier, snapshot.velocityModifierTick, tickInterval);
    HudPanelReading reading;
    reading.tick = tick;
    reading.speed = snapshot.velocity.speed;
    reading.showsThreshold = showsThreshold;
    reading.maxSpeed = snapshot.maxSpeed;
    reading.threshold = snapshot.threshold;
    // Not m_weaponMode: it also flips for the M4A1-S silencer and the R8's alternate fire.
    reading.isScoped = snapshot.isScoped == 1;
    reading.weaponClassName = snapshot.weaponClassName;
    reading.buttons = snapshot.buttons;
    reading.hasButtons = snapshot.hasButtons;
    reading.isOnGround = judgedGround;
    reading.isHit = snapshot.isHit;
    int hitSlot = snapshot.controllerIndex - 1;
    if (snapshot.isHit && hitSlot >= 0 && hitSlot < maxPlayerSlots) {
        int hitStateTick = snapshot.velocityModifierTick >= 0 ? snapshot.velocityModifierTick : tick;
        int kickBefore = 0;
        reading.hitPunchMs = HudHitPunchMsAt(gameTicks[(size_t)hitSlot], hitStateTick, &kickBefore);
        reading.hitImpactBack = HudHitImpactBack(kickBefore);
    }
    snapshot.hitPunchMs = reading.hitPunchMs;
    snapshot.hitImpactBack = reading.hitImpactBack;
    snapshot.shownModifier = hitDetector.ModifierAt(tick, snapshot.keysTick, tickInterval);
    reading.velocityModifier = snapshot.shownModifier;
    HudShowReading(reading, &panelTick, &panelFrame);
    HudShotLimit tickLimit = {showsThreshold, snapshot.threshold, panelFrame.isLimitUnknown};
    HudRecoveryInput tickRecovery;
    tickRecovery.itemDef = snapshot.weaponItemDef;
    tickRecovery.weaponMode = (int8_t)HudFireMode(snapshot.weaponMode);
    tickRecovery.isCrouched = (int8_t)snapshot.isCrouched;
    // The demo's reading of the tick shown: the panel's weapon can show a switch early (finding 8).
    int playerSlot = snapshot.controllerIndex - 1;
    const HudGameTick* shownState = playerSlot >= 0 && playerSlot < maxPlayerSlots && shownTick >= 0
                                        ? gameTicks[(size_t)playerSlot].At(shownTick)
                                        : nullptr;
    if (shownState != nullptr) {
        tickRecovery.heldItemDef = shownState->itemDef;
        tickRecovery.heldModeIndex = shownState->modeIndex;
    } else if (snapshot.weaponItemDef != 0 || snapshot.weaponDefinitionIndex > 0) {
        const HudWeapon* held = FindHudWeapon(snapshot.weaponItemDef);
        tickRecovery.heldItemDef =
            snapshot.weaponItemDef != 0 ? snapshot.weaponItemDef : (uint16_t)snapshot.weaponDefinitionIndex;
        tickRecovery.heldModeIndex = HudIsGameModeKnown(held, snapshot.weaponMode, snapshot.isScoped)
                                         ? (int8_t)HudGameModeIndex(held, snapshot.modeIndex)
                                         : (int8_t)-1;
    }
    if (tick != lastTickLimitTick) {
        bool isRecent =
            lastTickLimitTick >= 0 && tick > lastTickLimitTick && tick - lastTickLimitTick <= kHudMaxShotUpdateTicks;
        snapshot.shotLimit = isRecent ? lastTickLimit : tickLimit;
        snapshot.shotRecovery = HudShotRecovery(isRecent ? &lastTickRecovery : nullptr, tickRecovery);
        lastTickLimit = tickLimit;
        lastTickRecovery = tickRecovery;
        lastTickLimitTick = tick;
    }
    const HudWeapon* shotWeapon =
        snapshot.shotRecovery.itemDef != 0 ? FindHudWeapon(snapshot.shotRecovery.itemDef) : nullptr;
    int shotWindowTicks = HudRecoveryWindowTicks(shotWeapon, tickInterval);
    if (HudTickRecord* record = RetainSample(tick)) {
        if (record->shownTick < 0) {
            record->isNetworked = snapshot.velocity.source == HudSpeedSource::Networked;
            record->timeScale = snapshot.isSkipping ? 0.f : snapshot.timeScale;
            record->shownTick = IsShownTickFromSnapshots() ? shownTick : -1;
            record->limit = tickLimit;
            record->recovery = tickRecovery;
        }
    }
    if (frameSpectatedGap) {
        HudTrackerCall gap;
        gap.kind = HudTrackerCallKind::Gap;
        ApplyCall(tick, gap);
    }
    shotTracker.SetTickInterval(tickInterval);
    int shotTick = shotSimulationTime >= 0.f ? HudSimulationTick(shotSimulationTime, tickInterval) : shownTick;
    HudShotGame game;
    HudFactsSource factsSource = HudFactsSource::Live;
    bool hasGame = shots > 0 && snapshot.shotLimit.hasThreshold;
    if (hasGame) {
        game = JudgeShot(playerSlot, snapshot.pawnIndex, snapshot.shotRecovery.itemDef, shotTick, shotTime,
                         snapshot.steamId, snapshot.controllerIndex, &factsSource);
    }
    HudTrackerCall update;
    update.kind = HudTrackerCallKind::Update;
    update.tick = tick;
    update.speed = snapshot.velocity.speed;
    update.threshold = snapshot.threshold;
    update.hasThreshold = panelFrame.showsThreshold;
    update.isOnGround = (int8_t)judgedGround;
    update.shots = shots;
    update.shotLimit = snapshot.shotLimit;
    update.isHit = snapshot.isHit;
    update.recovery = snapshot.shotRecovery;
    update.hasGame = hasGame;
    update.game = game;
    ApplyCall(tick, update);
    panelFrame.shots = shotTracker;
    uint64_t player = HudPlayerKey(snapshot.steamId, snapshot.controllerIndex);
    snapshot.hasShotAdded = false;
    snapshot.shotCauseMs = -1;
    if (shots > 0 && snapshot.shotLimit.hasThreshold) {
        const HudJudgedShot& added = shotTracker.LastAdded();
        snapshot.hasShotAdded = true;
        snapshot.shotAdded = added;
        snapshot.shotCauseMs = added.freshTicks >= 0 ? (int)std::lround(added.freshTicks * tickInterval * 1000.f) : -1;
        HudShotRow row;
        row.shots = shots;
        row.speed = snapshot.velocity.speed;
        row.threshold =
            game.hasThreshold && !snapshot.shotLimit.isUnknown ? game.threshold : snapshot.shotLimit.threshold;
        row.isOnGround = snapshot.isOnGround;
        row.source = "watched";
        row.lastShotTime = shotTime;
        row.simulationTime = shotSimulationTime;
        NoteRowShot(player, added, game.hasRecord, TallyTick(shotSimulationTime >= 0.f ? shotTick : -1, tick),
                    shotWindowTicks, factsSource, row);
    }
    snapshot.shotList[0] = '\0';
    auto listShot = [&](int shotTick, HudShotVerdict verdict, int count) {
        for (int i = 0; i < count; i++) {
            size_t used = strlen(snapshot.shotList);
            snprintf(snapshot.shotList + used, sizeof(snapshot.shotList) - used, "%d:%s ", shotTick,
                     HudShotVerdictName(verdict));
        }
    };
    if (snapshot.hasShotAdded) {
        listShot(tick, snapshot.shotAdded.verdict, shots);
    }
    for (LateShot& unread : frameLateShots) {
        unread.tick = (isRepeatFrame ? tick + 1 : tick) - unread.ticksBefore;
        if (panelFrame.isLimitUnknown) {
            unread.verdict = HudShotVerdict::Unknown;
        }
        heldLateShots.push_back(unread);
    }
    frameLateShots.clear();
    if (!isRepeatFrame) {
        for (const LateShot& unread : heldLateShots) {
            int unreadTick = HudSimulationTick(unread.simulationTime, tickInterval);
            uint16_t unreadGun = unread.itemDef != 0 ? unread.itemDef : snapshot.shotRecovery.itemDef;
            int unreadMode = unread.itemDef != 0 ? unread.weaponMode : snapshot.shotRecovery.weaponMode;
            HudFactsSource unreadFacts = unread.factsSource;
            HudShotGame unreadGame =
                unread.hasGame ? unread.game
                               : JudgeShot(playerSlot, snapshot.pawnIndex, unreadGun, unreadTick, unread.lastShotTime,
                                           snapshot.steamId, snapshot.controllerIndex, &unreadFacts);
            HudTrackerCall added;
            added.kind = HudTrackerCallKind::AddShot;
            added.tick = unread.tick;
            added.speed = unread.speed;
            added.threshold = unread.threshold;
            added.verdict = unread.verdict;
            added.shots = unread.shots;
            added.isTickRead = unread.isTickRead;
            added.recovery = snapshot.shotRecovery;
            added.recovery.itemDef = unreadGun;
            added.recovery.weaponMode = (int8_t)unreadMode;
            added.hasGame = true;
            added.game = unreadGame;
            ApplyCall(tick, added);
            const HudJudgedShot& judged = shotTracker.LastAdded();
            listShot(unread.tick, judged.verdict, unread.shots);
            HudShotRow row;
            row.shots = unread.shots;
            row.speed = unread.isTickRead ? unread.speed : -1.f;
            row.threshold = unread.threshold;
            row.isOnGround = -1;
            row.source = unread.hasGame ? "record" : "watched";
            row.lastShotTime = unread.lastShotTime;
            row.simulationTime = unread.simulationTime;
            row.isTickRead = unread.isTickRead;
            NoteRowShot(player, judged, unreadGame.hasRecord, TallyTick(unreadTick, unread.tick), shotWindowTicks,
                        unreadFacts, row);
        }
        heldLateShots.clear();
        panelFrame.shots = shotTracker;
    }
    snapshot.round = gameRound.number;
    snapshot.firstShots = firstShotTally.Count(player, tick, gameRound.number, gameRound.isWarmup);
    panelFrame.tickInterval = tickInterval;
    panelFrame.tickFraction = tickClock.Fraction();
    NoteShownForLogs();
    DumpGraph(tick);
    HudPublishPanelFrame(PlayerClockFrame(tick));
}

enum HudSection { SectionEntitySystem, SectionSpectated, SectionLogs, SectionPublish, SectionCount };
static double sectionMicroseconds[SectionCount] = {};

struct SectionTimer {
    HudSection section;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~SectionTimer() {
        sectionMicroseconds[section] +=
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    }
};

struct ShotPlacement {
    float previousShotTime = -1.f;
    float cycle = -1.f;
    bool isOneWeapon = true;
};

// A shot on the tick of a switch goes down in the put-away weapon's magazine (finding 17).
static int CountPawnShots(HudShotDetector& detector, uint8_t* entitySystem, int tick, int pawnIndex,
                          CEntityHandle weapon, uint32_t* firedWeapon, float* lastShotTime, ShotPlacement* placement) {
    int shots = 0;
    HudMagazineReading magazine;
    *lastShotTime = -1.f;
    *firedWeapon = weapon.ToInt();
    *placement = ShotPlacement();
    if (detector.IsFollowing(pawnIndex) && detector.Weapon() != weapon.ToInt() &&
        HudReadMagazine(entitySystem, CEntityHandle(detector.Weapon()), &magazine)) {
        uint32_t putAway = detector.Weapon();
        shots +=
            detector.Update(tick, pawnIndex, putAway, magazine.clip, magazine.hasLastShotTime, magazine.lastShotTime);
        if (shots > 0) {
            *firedWeapon = putAway;
        }
        if (shots > 0 && magazine.hasLastShotTime) {
            *lastShotTime = magazine.lastShotTime;
        }
        if (shots > 1 && magazine.hasLastShotTime) {
            placement->previousShotTime = detector.PreviousShotTime();
            placement->cycle = HudReadCycle(entitySystem, CEntityHandle(putAway), magazine.lastShotTime, tickInterval);
        }
    }
    magazine = HudMagazineReading();
    if (!HudReadMagazine(entitySystem, weapon, &magazine)) {
        detector.Reset();
        return shots;
    }
    int current = detector.Update(tick, pawnIndex, weapon.ToInt(), magazine.clip, magazine.hasLastShotTime,
                                  magazine.lastShotTime);
    if (current > 0 && magazine.hasLastShotTime) {
        *lastShotTime = magazine.lastShotTime;
    }
    if (current > 0) {
        if (shots > 0) {
            placement->isOneWeapon = false;
        } else if (current > 1 && magazine.hasLastShotTime) {
            placement->previousShotTime = detector.PreviousShotTime();
            placement->cycle = HudReadCycle(entitySystem, weapon, magazine.lastShotTime, tickInterval);
        }
    }
    return shots + current;
}

struct PlacedShot {
    int shots;
    float lastShotTime;
    HudShotSpan span;
};

static std::vector<PlacedShot> PlaceShots(int shots, float lastShotTime, const ShotPlacement& placement,
                                          int tickWithout, int playerSlot) {
    HudShotUpdate update;
    update.shots = shots;
    update.newestTime = lastShotTime;
    update.cycle = placement.cycle;
    update.previousTime = placement.previousShotTime;
    update.tickWithout = tickWithout;
    std::vector<PlacedShot> placed;
    if (shots <= 1 || !placement.isOneWeapon || shots > kHudShotMarkers) {
        placed.push_back({shots, lastShotTime, HudShotSpanOf(update, shots - 1, tickInterval)});
        return placed;
    }
    HudReadFireTicks(playerSlot, HudShotTickFromTime(lastShotTime, tickInterval, tickWithout), &update);
    for (int i = 0; i < shots; i++) {
        int later = shots - 1 - i;
        float time = placement.cycle > 0.f ? lastShotTime - later * placement.cycle : lastShotTime;
        placed.push_back({1, time, HudShotSpanOf(update, i, tickInterval)});
    }
    return placed;
}

static bool VerdictOverTicks(const HudStateHistory& states, int tick, int first, int last, int playerSlot,
                             HudShotVerdict* verdict, HudStateSample* before, HudStateSample* after) {
    if (!states.Around(tick, before, after) || after->tick - before->tick > kHudTickBits) {
        return false;
    }
    *verdict = HudShotVerdict::Unknown;
    bool isFirst = true;
    for (int t = first; t <= last; t++) {
        HudStateSample b, a;
        if (!states.Around(t, &b, &a) || a.tick - b.tick > kHudTickBits) {
            *verdict = HudShotVerdict::Unknown;
            return true;
        }
        HudShotVerdict v = HudShotVerdictBetween(b, a, t, HudMovementTicks(playerSlot, b.tick, a.tick));
        if (!isFirst && v != *verdict) {
            *verdict = HudShotVerdict::Unknown;
            return true;
        }
        *verdict = v;
        isFirst = false;
    }
    return true;
}

static int TicksBeforeReading(const HudStateHistory& states, float lastShotTime, HudStateSample* before,
                              HudStateSample* after) {
    const HudStateSample* newest = states.Newest();
    if (newest == NULL || lastShotTime < 0.f) {
        return -1;
    }
    int shotTick = HudShotTickFromTime(lastShotTime, tickInterval);
    if (states.IsTickByTick() || !states.Around(shotTick, before, after) || after->tick - before->tick > kHudTickBits) {
        return -1;
    }
    return newest->tick - shotTick;
}

static void CountShots(uint8_t* entitySystem, CEntityHandle weaponHandle) {
    auto engine = GetEngine();
    auto demo = engine != NULL ? engine->GetDemoPlayer() : NULL;
    if (demo == NULL) {
        shotDetector.Reset();
        queuedShots.clear();
        return;
    }
    float lastShotTime = -1.f;
    uint32_t firedWeapon = 0;
    ShotPlacement placement;
    int shots = CountPawnShots(shotDetector, entitySystem, demo->GetDemoTick(), snapshot.pawnIndex, weaponHandle,
                               &firedWeapon, &lastShotTime, &placement);

    const HudStateSample* newest = spectatedStates.Newest();
    int tickWithout = -1;
    bool isStateAhead = HudIsStateAhead();
    if (!isStateAhead && previousReadingPawnIndex == snapshot.pawnIndex && previousReadingWeapon == firedWeapon) {
        tickWithout = previousReadingTick;
    }
    previousReadingTick = newest != NULL ? newest->tick : -1;
    previousReadingPawnIndex = snapshot.pawnIndex;
    previousReadingWeapon = weaponHandle.ToInt();
    if (shots <= 0) {
        return;
    }
    if (lastShotTime < 0.f) {
        int newestTick = newest != NULL ? newest->tick : HudSpectatedNewestTick();
        fireBullets.NoteDetected(snapshot.pawnIndex,
                                 tickWithout >= 0 ? tickWithout + 1 : newestTick - kHudMaxShotUpdateTicks, newestTick);
        pendingShots += shots;
        pendingShotTime = -1.f;
        pendingShotSimulationTime = newest != NULL ? (float)newest->tick * tickInterval : -1.f;
        return;
    }
    std::vector<PlacedShot> placed =
        PlaceShots(shots, lastShotTime, placement, tickWithout, snapshot.controllerIndex - 1);
    for (size_t i = 0; i < placed.size(); i++) {
        const PlacedShot& shot = placed[i];
        queuedShots.push_back({shot.shots, shot.lastShotTime, shot.span.likeliest, shot.span.first, shot.span.last});
        fireBullets.NoteDetected(snapshot.pawnIndex, shot.span.first, shot.span.last);
        if (placed.size() > 1) {
            Log("HUD: shot %d of %d in one update at %.4f, tick %d (%d to %d), cycle %.4f, shot before %.4f, "
                "reading without %d",
                (int)i + 1, (int)placed.size(), shot.lastShotTime, shot.span.likeliest, shot.span.first, shot.span.last,
                placement.cycle, placement.previousShotTime, tickWithout);
        }
    }
}

static void TakeQueuedShots() {
    if (!snapshot.isValid || snapshot.isSkipping) {
        queuedShots.clear();
        return;
    }
    for (size_t i = 0; i < queuedShots.size();) {
        const QueuedShot& queued = queuedShots[i];
        if (shownTick != -1 && queued.tick > shownTick) {
            if (queued.tick - shownTick > kHudMaxShotUpdateTicks) {
                queuedShots.erase(queuedShots.begin() + i);
            } else {
                i++;
            }
            continue;
        }
        int ticksBefore = shownTick != -1 ? shownTick - queued.tick : 0;
        bool isSpan = queued.first < queued.last;
        HudStateSample before, after;
        HudShotVerdict verdict = HudShotVerdict::Unknown;
        if ((ticksBefore > 0 || isSpan) && ticksBefore >= 0 && ticksBefore <= kMaxShotTicksBehind &&
            VerdictOverTicks(spectatedStates, queued.tick, queued.first, queued.last, snapshot.controllerIndex - 1,
                             &verdict, &before, &after)) {
            if (before.limit.hasThreshold || after.limit.hasThreshold) {
                LateShot unread;
                unread.ticksBefore = ticksBefore;
                unread.tick = 0;
                unread.verdict = verdict;
                unread.shots = queued.shots;
                unread.speed = after.speed;
                unread.threshold = before.limit.hasThreshold ? before.limit.threshold : after.limit.threshold;
                unread.isTickRead = !isSpan && queued.tick == after.tick;
                unread.lastShotTime = queued.lastShotTime;
                unread.simulationTime = (float)queued.tick * tickInterval;
                pendingLateShots.push_back(unread);
            }
        } else if (isSpan && ticksBefore >= 0 && ticksBefore <= kMaxShotTicksBehind) {
            if (lastTickLimit.hasThreshold) {
                LateShot unread = {};
                unread.ticksBefore = ticksBefore;
                unread.verdict = HudShotVerdict::Unknown;
                unread.shots = queued.shots;
                unread.speed = -1.f;
                unread.threshold = lastTickLimit.threshold;
                unread.isTickRead = false;
                unread.lastShotTime = queued.lastShotTime;
                unread.simulationTime = (float)queued.tick * tickInterval;
                pendingLateShots.push_back(unread);
            }
        } else if (ticksBefore <= kMaxShotTicksBehind) {
            pendingShots += queued.shots;
            pendingShotTime = queued.lastShotTime;
            pendingShotSimulationTime = (float)queued.tick * tickInterval;
        }
        queuedShots.erase(queuedShots.begin() + i);
    }
}

static void CountOtherPlayersShots(uint8_t* entitySystem, int newestOtherTick) {
    auto engine = GetEngine();
    auto demo = engine != NULL ? engine->GetDemoPlayer() : NULL;
    if (demo == NULL) {
        return;
    }
    int tick = demo->GetDemoTick();
    bool isSkipping = demo->IsSkipping();

    PlayerController controllers[maxPlayerSlots];
    int count = ListPlayerControllers(controllers, maxPlayerSlots);
    for (int i = 0; i < count; i++) {
        const PlayerController& controller = controllers[i];
        int slot = controller.entityIndex - 1;
        if (controller.isHltv || slot < 0 || slot >= maxPlayerSlots) {
            continue;
        }
        OtherPlayer& other = otherPlayers[slot];
        HudShotDetector& detector = other.detector;
        CEntityIdentity* identity = FindPlayerController(controller.entityIndex, controller.steamId);
        CEntityIdentity* pawnIdentity =
            identity != NULL && controller.isAlive ? HudFindPawn(entitySystem, identity) : NULL;
        int pawnIndex = pawnIdentity != NULL ? pawnIdentity->GetEntityIndex().Get() : 0;
        if (pawnIdentity == NULL) {
            other = OtherPlayer();
            otherClockDead[(size_t)slot] = true;
            continue;
        }
        HudRecoveryClock& clock = otherClocks[(size_t)slot];
        if (otherClockDead[(size_t)slot]) {
            clock.Clear();
            otherClockDead[(size_t)slot] = false;
        }
        bool isSpectatedPawn = pawnIndex == snapshot.pawnIndex;
        bool keepsShots = !isSpectatedPawn || !other.isSpectated;
        other.isSpectated = isSpectatedPawn;

        const uint8_t* pawn = (const uint8_t*)pawnIdentity->m_pInstance;
        CEntityHandle weaponHandle;
        if (!HudReadActiveWeaponHandle(pawn, &weaponHandle)) {
            other = OtherPlayer();
            continue;
        }
        uint32_t firedWeapon = 0;
        float lastShotTime = -1.f;
        ShotPlacement placement;
        int shots = CountPawnShots(detector, entitySystem, tick, pawnIndex, weaponHandle, &firedWeapon, &lastShotTime,
                                   &placement);

        uint32_t previousWeapon = other.weapon;
        int previousMode = other.weaponMode;
        int previousScoped = other.isScoped;
        CEntityIdentity* weaponIdentity = GetEntityIdentity(entitySystem, weaponHandle.GetEntryIndex());
        other.weapon = weaponHandle.ToInt();
        other.weaponMode = weaponIdentity != NULL ? HudReadWeaponMode((const uint8_t*)weaponIdentity->m_pInstance) : -1;
        other.isScoped = HudReadIsScoped(pawn);
        const HudStateSample* previous = other.states.Newest();
        int tickWithout = previous != NULL && previousWeapon == firedWeapon ? previous->tick : -1;
        HudGameTick gameTick;
        HudStateSample sample =
            HudReadStateSample(entitySystem, pawn, weaponHandle, tickInterval, isNetworkedVelocityTrusted, &gameTick);
        other.states.Push(sample);
        bool isPredicted = isSpectatedPawn && newestOtherTick >= 0 && sample.tick > newestOtherTick;
        if (sample.isValid && !isPredicted) {
            gameTicks[(size_t)slot].Note(gameTick);
        }
        const HudStateSample* sampled = other.states.Newest();
        if (isSkipping || !keepsShots) {
            clock.Clear();
        } else if (sample.isValid && sampled != NULL && sampled->tick == sample.tick) {
            HudTickState state;
            state.isCrouched = (int8_t)sample.isCrouched;
            state.isOnGround = gameTick.isOnGround;
            state.heldItemDef = gameTick.itemDef;
            state.heldModeIndex = gameTick.modeIndex;
            clock.Note(sample.tick, state);
        }
        if (shots <= 0 || isSkipping || !keepsShots) {
            continue;
        }

        HudPawnReading reading;
        if (!HudReadPawn(entitySystem, identity, &reading)) {
            continue;
        }
        HudPawnReading fired = reading;
        if (firedWeapon != weaponHandle.ToInt()) {
            HudReadWeaponAt(entitySystem, CEntityHandle(firedWeapon), &fired);
        }
        if (previousWeapon == firedWeapon) {
            fired.weaponMode = previousMode;
            fired.isScoped = previousScoped;
        }
        HudWeaponLimit limit = HudLimitOf(fired);
        if (!limit.showsThreshold) {
            continue;
        }
        bool isLimitUnknown =
            fired.weapon != NULL &&
            HudIsLimitUnknown(HudReadFieldStatus(), fired.weapon->maxSpeedScoped != fired.weapon->maxSpeedUnscoped);
        float speed = -1.f;
        if (reading.hasServerVelocity && isNetworkedVelocityTrusted) {
            speed = HudHorizontalSpeed(reading.serverVelocity[0], reading.serverVelocity[1]);
        }
        HudShotVerdict verdict =
            speed >= 0.f ? HudShotVerdictFor(speed, limit.threshold, reading.isOnGround) : HudShotVerdict::Unknown;
        HudStateSample before, after;
        int ticksBefore = TicksBeforeReading(other.states, lastShotTime, &before, &after);
        bool isTickRead = true;
        if (ticksBefore >= 0) {
            int shotTick = other.states.Newest()->tick - ticksBefore;
            verdict = HudShotVerdictBetween(before, after, shotTick, HudMovementTicks(slot, before.tick, after.tick));
            isTickRead = shotTick == after.tick;
            speed = isTickRead ? after.speed : -1.f;
        }

        std::vector<PlacedShot> placed;
        if (lastShotTime >= 0.f) {
            placed = PlaceShots(shots, lastShotTime, placement, tickWithout, slot);
        } else {
            placed.push_back({shots, lastShotTime, {-1, -1, -1}});
        }
        const HudStateSample* newest = other.states.Newest();
        for (const PlacedShot& shot : placed) {
            if (shot.span.likeliest >= 0) {
                fireBullets.NoteDetected(pawnIndex, shot.span.first, shot.span.last);
            } else if (newest != NULL) {
                int from = tickWithout >= 0 ? tickWithout + 1 : newest->tick - kHudMaxShotUpdateTicks;
                fireBullets.NoteDetected(pawnIndex, from, newest->tick);
            }
        }
        for (size_t shotIndex = 0; shotIndex < placed.size(); shotIndex++) {
            const PlacedShot& shot = placed[shotIndex];
            PendingOtherShot pending;
            pending.ticksBefore = ticksBefore > 0 ? ticksBefore : 0;
            pending.verdict = verdict;
            pending.row.isTickRead = isTickRead;
            pending.row.speed = speed;
            if (shotIndex + 1 < placed.size()) {
                HudShotVerdict spanVerdict = HudShotVerdict::Unknown;
                HudStateSample spanBefore, spanAfter;
                bool hasReadings =
                    newest != NULL && VerdictOverTicks(other.states, shot.span.likeliest, shot.span.first,
                                                       shot.span.last, slot, &spanVerdict, &spanBefore, &spanAfter);
                pending.verdict = hasReadings ? spanVerdict : HudShotVerdict::Unknown;
                pending.row.isTickRead =
                    hasReadings && shot.span.first == shot.span.last && shot.span.likeliest == spanAfter.tick;
                pending.row.speed = pending.row.isTickRead ? spanAfter.speed : -1.f;
                pending.ticksBefore =
                    newest != NULL && newest->tick > shot.span.likeliest ? newest->tick - shot.span.likeliest : 0;
            }
            pending.player = HudPlayerKey(controller.steamId, controller.entityIndex);
            pending.row.steamId = controller.steamId;
            pending.row.shots = shot.shots;
            pending.row.threshold = limit.threshold;
            pending.row.isOnGround = reading.isOnGround;
            pending.row.source = "background";
            pending.row.lastShotTime = shot.lastShotTime;
            pending.row.simulationTime = reading.hasSimulationTime ? reading.simulationTime : -1.f;
            pending.shotTick = shot.span.likeliest;
            int clockTick = shot.span.likeliest >= 0 ? shot.span.likeliest : newest != NULL ? newest->tick : tick;
            HudShotGame game;
            HudFactsSource factsSource = HudFactsSource::Live;
            bool isOneTick = shot.span.likeliest >= 0 && shot.span.first == shot.span.last;
            if (isOneTick && fired.weapon != NULL) {
                game = JudgeShot(slot, pawnIndex, fired.weapon->itemDefinitionIndex, shot.span.likeliest,
                                 shot.lastShotTime, controller.steamId, controller.entityIndex, &factsSource);
            }
            pending.row.facts = HudFactsSourceName(factsSource);
            bool isThisReading = ticksBefore < 0 && shotIndex + 1 == placed.size();
            if (isLimitUnknown) {
                pending.verdict = HudShotVerdict::Unknown;
            } else if (game.hasThreshold && isThisReading && speed >= 0.f) {
                pending.verdict = HudShotVerdictFor(speed, game.threshold, reading.isOnGround);
                pending.row.threshold = game.threshold;
            }
            HudJudgedShot judged =
                HudJudgeBurstShot(clock, clockTick, pending.verdict, fired.weapon, HudFireMode(fired.weaponMode),
                                  shot.shots, tickInterval, &game, &pending.start);
            NoteTallyShot(pending, judged, game);
            pending.windowTicks = HudRecoveryWindowTicks(fired.weapon, tickInterval);
            pendingOtherShots.push_back(pending);
        }
    }
}

static void RecordOtherPlayersShots(uint8_t* entitySystem, int tick) {
    if (pendingOtherShots.empty() || tick == otherShotsFrameTick) {
        otherShotsFrameTick = tick;
        return;
    }
    otherShotsFrameTick = tick;
    // A player's state can come a tick behind the others'.
    int frameShownTick = -1;
    if (!HudReadShownTick(entitySystem, snapshot.pawnIndex, HudPawnReading(), tickInterval, &frameShownTick)) {
        frameShownTick = -1;
    }
    for (PendingOtherShot& pending : pendingOtherShots) {
        if (pending.shotTick >= 0 && frameShownTick >= pending.shotTick &&
            frameShownTick - pending.shotTick <= kMaxShotTicksBehind) {
            pending.ticksBefore = frameShownTick - pending.shotTick;
        }
        int tallyTick = TallyTick(pending.shotTick, tick - pending.ticksBefore);
        HudTallyResult record = firstShotTally.Record(pending.player, tallyTick, gameRound.number, pending.verdict,
                                                      false, pending.start, pending.windowTicks);
        pending.row.tick = tallyTick;
        pending.row.round = gameRound.number;
        pending.row.record = HudTallyRecordName(record);
        HudCsvWriteShotRow(pending.row);
    }
    pendingOtherShots.clear();
}

static bool IsDemoSkipping() {
    auto engine = GetEngine();
    auto demo = engine != NULL ? engine->GetDemoPlayer() : NULL;
    return demo == NULL || demo->IsSkipping();
}

// Shots no magazine shows (finding 40): one on the tick its shooter died, whose weapon drops in the same update,
// and a Glock burst's later bullets, which don't move m_fLastShotTime.
static void RecordOnlyShots(uint8_t* entitySystem, int newestTick, bool isSkipping) {
    if (isSkipping || newestTick < 0) {
        fireBullets.SetWatchedFrom(INT_MAX);
        return;
    }
    if (fireBullets.WatchedFrom() == INT_MAX) {
        fireBullets.SetWatchedFrom(newestTick);
    }
    std::vector<HudFireBullets> records;
    fireBullets.TakeRecordOnlyShots(newestTick, &records);
    if (records.empty()) {
        return;
    }
    PlayerController controllers[maxPlayerSlots];
    int count = ListPlayerControllers(controllers, maxPlayerSlots);
    for (const HudFireBullets& record : records) {
        int pawnIndex = HudFireBulletsEntityIndex(record.player);
        const PlayerController* shooter = NULL;
        for (int i = 0; i < count && shooter == NULL; i++) {
            if (controllers[i].isHltv) {
                continue;
            }
            CEntityIdentity* identity = FindPlayerController(controllers[i].entityIndex, controllers[i].steamId);
            CEntityIdentity* pawn = identity != NULL ? HudFindPawn(entitySystem, identity) : NULL;
            if (pawn != NULL && pawn->GetEntityIndex().Get() == pawnIndex) {
                shooter = &controllers[i];
            }
        }
        const HudWeapon* weapon = record.itemDef <= 0xFFFF ? FindHudWeapon((uint16_t)record.itemDef) : NULL;
        int slot = shooter != NULL ? shooter->entityIndex - 1 : -1;
        if (shooter == NULL || slot < 0 || slot >= maxPlayerSlots || weapon == NULL ||
            !HudWeaponShowsThreshold(weapon->category)) {
            continue;
        }
        const HudGameTicks& ticks = gameTicks[(size_t)slot];
        if (ticks.At(record.tick) == NULL) {
            continue;
        }
        bool isDying = HudIsShotOnDeathTick(readTicks, record.tick + 1, shooter->isAlive);
        HudLiveShot live;
        live.ticks = &ticks;
        live.shotTick = record.tick + 1;
        live.weapon = weapon;
        live.record = &record;
        live.isRecordOnly = true;
        live.isShooterDying = isDying;
        WithHistoryFile(shooter->steamId, shooter->entityIndex, &live);
        HudLiveJudgement judgement = HudJudgeLiveShot(live, tickInterval);
        CountFacts(judgement.source);
        const HudShotGame& game = judgement.game;
        int shotTick = live.shotTick;
        float speed = judgement.speed;
        float threshold = GetHudAccuracyThreshold(GetHudWeaponMaxSpeed(*weapon, game.modeIndex));
        bool isLimitUnknown =
            HudIsLimitUnknown(HudReadFieldStatus(), weapon->maxSpeedScoped != weapon->maxSpeedUnscoped);
        HudShotVerdict bySpeed = speed >= 0.f && !isLimitUnknown
                                     ? HudShotVerdictFor(speed, threshold, judgement.isOnGround)
                                     : HudShotVerdict::Unknown;
        HudShotVerdict verdict = HudRecordVerdict(&game, bySpeed);
        int weaponMode = HudFireMode(record.mode);
        bool isSpectated = pawnIndex == snapshot.pawnIndex;
        recordOnlyShots++;
        recordOnlyDying += isDying ? 1 : 0;
        if (loggedRecordOnly < 20) {
            loggedRecordOnly++;
            Log("HUD: a shot only its record has: tick %d, player %llu (pawn %d), item %u, %s%s, %s by %s", shotTick,
                (unsigned long long)shooter->steamId, pawnIndex, record.itemDef,
                isDying ? "fired on the tick the shooter died" : "no magazine shot claims it",
                isSpectated ? ", spectated" : "", HudShotVerdictName(verdict), game.isJudged ? "its record" : "speed");
        }

        if (isSpectated) {
            LateShot unread;
            unread.ticksBefore = 0;
            unread.tick = 0;
            unread.verdict = verdict;
            unread.shots = 1;
            unread.speed = speed;
            unread.threshold = threshold;
            unread.isTickRead = speed >= 0.f;
            unread.lastShotTime = -1.f;
            unread.simulationTime = (float)shotTick * tickInterval;
            unread.hasGame = true;
            unread.game = game;
            unread.factsSource = judgement.source;
            unread.itemDef = weapon->itemDefinitionIndex;
            unread.weaponMode = weaponMode;
            pendingRecordOnly.push_back(unread);
            continue;
        }

        PendingOtherShot pending;
        HudJudgedShot judged = HudJudgeBurstShot(otherClocks[(size_t)slot], shotTick, bySpeed, weapon, weaponMode, 1,
                                                 tickInterval, &game, &pending.start);
        NoteTallyShot(pending, judged, game);
        pending.windowTicks = HudRecoveryWindowTicks(weapon, tickInterval);
        pending.player = HudPlayerKey(shooter->steamId, shooter->entityIndex);
        pending.shotTick = shotTick;
        pending.ticksBefore = newestTick > shotTick ? newestTick - shotTick : 0;
        pending.row.steamId = shooter->steamId;
        pending.row.shots = 1;
        pending.row.speed = speed;
        pending.row.threshold = threshold;
        pending.row.isOnGround = judgement.isOnGround;
        pending.row.source = "record";
        pending.row.facts = HudFactsSourceName(judgement.source);
        pending.row.isTickRead = speed >= 0.f;
        pendingOtherShots.push_back(pending);
    }
}

static double networkUpdateMicroseconds = 0.0;

static void UpdateOnNetwork() {
    if (!isPlayingDemo) {
        return;
    }
    uint8_t* entitySystem = GetEntitySystem();
    if (entitySystem == NULL || !ResolveSchemaFields()) {
        return;
    }
    networkUpdates++;
    int newestOtherTick = -1;
    if (!HudReadShownTick(entitySystem, snapshot.pawnIndex, HudPawnReading(), tickInterval, &newestOtherTick)) {
        newestOtherTick = -1;
    }
    lastNetworkOtherTick = newestOtherTick;
    if (newestOtherTick >= 0) {
        readTicks.Note(newestOtherTick);
    }
    CountOtherPlayersShots(entitySystem, newestOtherTick);
    if (newestOtherTick >= 0) {
        if (lastStateTick >= 0 && newestOtherTick >= lastStateTick) {
            int step = newestOtherTick - lastStateTick;
            stateTickSteps[step < 3 ? step : 3]++;
        }
        lastStateTick = newestOtherTick;
    }
    if (snapshot.pawnIndex <= 0) {
        RecordOnlyShots(entitySystem, newestOtherTick, IsDemoSkipping());
        return;
    }
    CEntityIdentity* pawnIdentity = GetEntityIdentity(entitySystem, snapshot.pawnIndex);
    const uint8_t* pawn = pawnIdentity != NULL && IsPlausiblePointer(pawnIdentity->m_pInstance)
                              ? (const uint8_t*)pawnIdentity->m_pInstance
                              : NULL;
    CEntityHandle handle;
    if (HudCaptureSpectated(snapshot.pawnIndex, pawn, tickInterval, &handle)) {
        if (spectatedStatePawnIndex != snapshot.pawnIndex) {
            spectatedStates.Clear();
            queuedShots.clear();
            spectatedStatePawnIndex = snapshot.pawnIndex;
        }
        spectatedStates.Push(HudReadStateSample(entitySystem, pawn, handle, tickInterval, isNetworkedVelocityTrusted));
        CountShots(entitySystem, handle);
    } else {
        spectatedStates.Clear();
        queuedShots.clear();
        shotDetector.Reset();
    }

    RecordOnlyShots(entitySystem, newestOtherTick >= 0 ? newestOtherTick : HudSpectatedNewestTick(), IsDemoSkipping());
}

static HudDrawnRow drawnStart;
static int drawnFrame = 0;

void HudOnNetworkUpdate() {
    drawnStart.networkUpdates++;
    auto start = std::chrono::steady_clock::now();
    UpdateOnNetwork();
    networkUpdateMicroseconds +=
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
}

static void NoteDrawnStart() {
    if (!HudCsvIsDrawnLogOn() || !snapshot.isValid) {
        return;
    }
    drawnStart.frame = drawnFrame;
    drawnStart.tick = snapshot.tick;
    drawnStart.isPaused = snapshot.isPaused;
    drawnStart.timeScale = snapshot.timeScale;
    drawnStart.isSkipping = snapshot.isSkipping;
    drawnStart.steamId = snapshot.steamId;
    drawnStart.startShownTick = snapshot.keysTick;
    memcpy(drawnStart.startPosition, snapshot.position, sizeof(drawnStart.startPosition));
    drawnStart.hasStartSimulationTime = snapshot.hasSimulationTime;
    drawnStart.startSimulationTime = snapshot.simulationTime;
    drawnStart.startCommandTick = HudKeysLatestTick(snapshot.controllerIndex - 1);
}

void HudOnRenderStart() {
    if (!isPlayingDemo || drawnStart.frame == 0 || !HudCsvIsDrawnLogOn()) {
        return;
    }
    SpectatedPlayer spectated;
    uint8_t* entitySystem = GetEntitySystem();
    if (entitySystem == NULL || !GetSpectatedPlayer(&spectated) || spectated.steamId != drawnStart.steamId) {
        return;
    }
    CEntityIdentity* controller = FindPlayerController(spectated.controllerEntityIndex, spectated.steamId);
    HudDrawnRow row = drawnStart;
    if (controller == NULL || !HudReadDrawn(entitySystem, controller, &row)) {
        return;
    }
    HudPawnReading own;
    own.hasSimulationTime = row.hasSimulationTime;
    own.simulationTime = row.simulationTime;
    if (!HudReadShownTick(entitySystem, row.pawnIndex, own, tickInterval, &row.shownTick)) {
        row.shownTick = -1;
    }
    row.commandTick = HudKeysLatestTick(spectated.controllerEntityIndex - 1);
    HudCsvWriteDrawnRow(row);
}

static void UpdateHud() {
    drawnStart = HudDrawnRow();
    drawnFrame++;
    HudCsvOnFrameStart();
    ShowPanelUnlessHidden();

    if (!isPlayingDemo) {
        HudClearCapture();
        hitDetector.Reset();
        shotDetector.Reset();
        pendingShots = 0;
        if (wasPlayingDemo) {
            ForgetShotsInFlight();
            velocityTracker.Reset();
            firstShotTally.Clear();
            for (OtherPlayer& other : otherPlayers) {
                other = OtherPlayer();
            }
            otherClockDead.assign(otherClockDead.size(), false);
            fireBullets.Clear();
            for (HudGameTicks& ticks : gameTicks) {
                ticks.Clear();
            }
            hasLoggedFireBullets = false;
            loggedRecordOnly = 0;
            lastTickLimitTick = -1;
            otherShotsFrameTick = -1;
            HudGameReadOnDemoStop();
            isNetworkedVelocityTrusted = false;
            if (retention != NULL) {
                retention->Clear();
            }
            historyAlignment = HudAlignment();
            historyAlignmentTick = -1;
            hasLoggedAlignmentFailure = false;
            HudReviewOnDemoStop();
            HudRestoreSpectatingConVars();
            HudKeysReset();
            playerClock.Reset();
            fileFollower.Clear();
            HudCsvOnDemoStopped();
        }
        wasPlayingDemo = false;
        lastFrameTick = -1;
        pauseTick.Reset();
        resumeSpeed.Reset();
        wasPausedLastFrame = false;
        hasLoggedPauseStepBack = false;
        snapshot = HudFrameReading();
        PublishPanel(-1);
        return;
    }

    auto engine = GetEngine();
    auto demo = engine != NULL ? engine->GetDemoPlayer() : NULL;
    if (demo == NULL) {
        snapshot.isValid = false;
        PublishPanel(-1);
        return;
    }

    if (!wasPlayingDemo) {
        wasPlayingDemo = true;
        float demoTickInterval = demo->TicksToTime(1);
        if (demoTickInterval > 0.f && demoTickInterval < 0.1f) {
            tickInterval = demoTickInterval;
            velocityTracker.SetTickInterval(tickInterval);
        }
        Log("HUD: demo started, tick interval %.5f s, %d ticks", demoTickInterval, demo->GetTotalDemoTicks());
        HudRunDevCommands();
        HudStartFollow();
        HudSetSpectatingConVars();
    }

    snapshot.isPaused = demo->IsPlaybackPaused();
    snapshot.timeScale = demo->GetPlaybackTimeScale();
    snapshot.isSkipping = demo->IsSkipping();
    if (KeepSlowMotionOnResume(engine)) {
        snapshot.timeScale = demo->GetPlaybackTimeScale();
    }
    int readTick = demo->GetDemoTick();
    int tick = pauseTick.Update(readTick, snapshot.isPaused, snapshot.isSkipping);
    LogPauseChanges(readTick, tick);
    HandleSeek(tick);
    snapshot.tick = tick;
    double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    frameNowSeconds = now;
    tickClock.Update(tick, snapshot.isPaused, snapshot.isSkipping ? 1.f : snapshot.timeScale, now, tickInterval);

    uint8_t* entitySystem = NULL;
    bool hasSchema = false;
    {
        SectionTimer timer{SectionEntitySystem};
        entitySystem = GetEntitySystem();
        hasSchema = entitySystem != NULL && ResolveSchemaFields();
    }
    if (!hasSchema) {
        if (entitySystem != NULL && AreRequiredSchemaFieldsMissing() && !hasLoggedUnreadablePlayers) {
            hasLoggedUnreadablePlayers = true;
            Log("%s%s", kHudLogFieldsOff, kHudFeaturePlayers);
        }
        snapshot.isValid = false;
        velocityTracker.Reset();
        PublishPanel(tick);
        return;
    }
    HudReadFieldStatus();
    gameRound = HudReadRound(entitySystem);
    if (snapshot.isSkipping) {
        firstShotTally.Break();
        pendingOtherShots.clear();
    } else {
        firstShotTally.Watch(tick, gameRound.number, gameRound.isFreezePeriod);
        RecordOtherPlayersShots(entitySystem, tick);
    }

    {
        SectionTimer timer{SectionSpectated};
        snapshot.isValid = UpdateSpectated(entitySystem, tick);
    }
    NoteDrawnStart();
    NotePlayerClock();
    if (snapshot.isValid && snapshot.velocity.source == HudSpeedSource::Networked) {
        isNetworkedVelocityTrusted = true;
    }
    if (!snapshot.isValid) {
        velocityTracker.Reset();
    }
    HudUpdateFollow(ReviewFrame());
    steadyLead.Update(snapshot.isSkipping, snapshot.timeScale, tick,
                      snapshot.isValid && shownTick != -1 && !snapshot.isPaused && IsShownTickFromSnapshots(),
                      shownTick - tick);
    // By the tick on screen: under TrueView the network readings jump ahead all the time.
    constexpr int kMaxGapTicks = 64;
    if (snapshot.isValid && shownTick != -1) {
        if (lastGapShownTick != -1 && shownTick - lastGapShownTick > 1 &&
            shownTick - lastGapShownTick <= kMaxGapTicks) {
            pendingSpectatedGap = true;
        }
        lastGapShownTick = shownTick;
    } else {
        lastGapShownTick = -1;
    }
    TakeQueuedShots();
    if (snapshot.isValid && !snapshot.isSkipping && shownTick != -1) {
        for (LateShot& shot : pendingRecordOnly) {
            int simTick = HudSimulationTick(shot.simulationTime, tickInterval);
            if (shownTick >= simTick && shownTick - simTick <= kMaxShotTicksBehind) {
                shot.ticksBefore = shownTick - simTick;
                pendingLateShots.push_back(shot);
            }
        }
    }
    pendingRecordOnly.clear();
    snapshot.shots = snapshot.isValid && !snapshot.isSkipping ? pendingShots : 0;
    snapshot.shotsTaken = 0;
    frameShotTime = pendingShotTime;
    frameShotSimulationTime = pendingShotSimulationTime;
    pendingShots = 0;
    frameLateShots.swap(pendingLateShots);
    pendingLateShots.clear();
    frameSpectatedGap = pendingSpectatedGap;
    pendingSpectatedGap = false;
    if (!snapshot.isValid || snapshot.isSkipping) {
        frameLateShots.clear();
        frameSpectatedGap = false;
    }

    {
        SectionTimer timer{SectionPublish};
        UpdateHistoryFile(tick);
        HudUpdateReview(ReviewFrame(), panelFrame);
        PublishPanel(tick);
    }
    SectionTimer timer{SectionLogs};
    HudCsvWriteRow(snapshot);
    HudCsvWriteFrameRow(snapshot);
    ProbeAllPlayers(entitySystem, tick);
}

const HudFrameReading& GetHudFrameReading() { return snapshot; }

static double updateTotalMicroseconds = 0.0;
static double updateMaxMicroseconds = 0.0;
static int updateFrames = 0;
static std::chrono::steady_clock::time_point updateWindowStart = std::chrono::steady_clock::now();

void HudOnFrameStart() {
    HudMirrorPanelPositions();
    auto start = std::chrono::steady_clock::now();
    UpdateHud();
    auto end = std::chrono::steady_clock::now();

    if (!isPlayingDemo) {
        return;
    }
    double microseconds = std::chrono::duration<double, std::micro>(end - start).count();
    updateTotalMicroseconds += microseconds;
    updateMaxMicroseconds = microseconds > updateMaxMicroseconds ? microseconds : updateMaxMicroseconds;
    updateFrames++;
    if (std::chrono::duration<double>(end - updateWindowStart).count() >= 30.0) {
        Log("%s%.1f%s, %.1f us max over %d%s%d%s%s", kHudLogUpdateCost, updateTotalMicroseconds / updateFrames,
            kHudLogAverage, updateMaxMicroseconds, updateFrames, kHudLogFrames, HudTakeProbeFaultCount(), kHudLogProbes,
            HudCsvIsEnabled() ? " (CSV logging on)" : "");
        Log("HUD update breakdown per frame: entity system %.1f us, spectated %.1f us, logs %.1f us, publish %.1f us, "
            "network update %.1f us",
            sectionMicroseconds[SectionEntitySystem] / updateFrames,
            sectionMicroseconds[SectionSpectated] / updateFrames, sectionMicroseconds[SectionLogs] / updateFrames,
            sectionMicroseconds[SectionPublish] / updateFrames, networkUpdateMicroseconds / updateFrames);
        Log("HUD network updates: %d over %d frames; newest state moved 0 ticks %d, 1 tick %d, 2 ticks %d, 3+ ticks %d",
            networkUpdates, updateFrames, stateTickSteps[0], stateTickSteps[1], stateTickSteps[2], stateTickSteps[3]);
        Log("HUD game shots: %d FireBullets records (%d unreadable); shot row %d shots, %d with a record, %d judged by "
            "it; tally %d shots, %d with a record, %d judged by it; %d recovering; %d only from their record "
            "(%d on the tick the shooter died); facts: %d from the history file, %d live with Extra's attack time, "
            "%d live",
            fireBulletsRead, fireBulletsUnreadable, rowShotsJudged, rowShotsJoined, rowShotsByRecord, tallyShotsJudged,
            tallyShotsJoined, tallyShotsByRecord, recoveringShots, recordOnlyShots, recordOnlyDying, factsFromFile,
            factsFromExtra, factsLive);
        fireBulletsRead = fireBulletsUnreadable = 0;
        rowShotsJudged = rowShotsJoined = rowShotsByRecord = 0;
        tallyShotsJudged = tallyShotsJoined = tallyShotsByRecord = recoveringShots = 0;
        recordOnlyShots = recordOnlyDying = 0;
        factsFromFile = factsFromExtra = factsLive = 0;
        networkUpdates = 0;
        for (int& steps : stateTickSteps) {
            steps = 0;
        }
        networkUpdateMicroseconds = 0.0;
        for (double& section : sectionMicroseconds) {
            section = 0.0;
        }
        updateTotalMicroseconds = 0.0;
        updateMaxMicroseconds = 0.0;
        updateFrames = 0;
        updateWindowStart = end;
    }
}
