#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "events.h"
#include "hud_contract.h"
#include "recent.h"
#include "status.h"
#include "window_model.h"

static SessionView Feed(const std::vector<EventLine>& events) {
    SessionView view;
    for (const EventLine& event : events) {
        view.Apply(event);
    }
    return view;
}

TEST_CASE("window: event lines carry the console's text, one line each") {
    CHECK(EventLines(kEventRefused, "Error: no demo") == "refused\tError: no demo\n");
    CHECK(EventLines(kEventStep, "a\nb\r\n") == "step\ta\nstep\tb\nstep\t\n");
    EventLine line = ParseEventLine("summary\t  46 first shots: 31 accurate\r");
    CHECK(line.kind == "summary");
    CHECK(line.text == "  46 first shots: 31 accurate");
    line = ParseEventLine("cs-demo-ui 1.14.0");
    CHECK(line.kind == kEventStep);
    CHECK(line.text == "cs-demo-ui 1.14.0");
}

TEST_CASE("window: the HUD's log sentences get their kind") {
    HudLogWatch watch;
    std::vector<EventLine> said = watch.Feed(std::string(kHudLogFirstFrame) + "\n");
    REQUIRE(said.size() == 1);
    CHECK(said[0].kind == kEventHud);
    said = watch.Feed(std::string("x ") + kHudLogInactive + "\n" + kHudLogFieldsOff + "hits\n");
    REQUIRE(said.size() == 2);
    CHECK(said[0].kind == kEventWarning);
    CHECK(said[1].kind == kEventWarning);
    said = watch.Feed(std::string(kHudLogKillsIndexed) + "20\n");
    REQUIRE(said.size() == 1);
    CHECK(said[0].kind == kEventStep);
    CHECK(said[0].text.find("their kills, deaths and bad shots") != std::string::npos);
}

TEST_CASE("window: a session's rows follow its events") {
    SessionView view =
        Feed({{kEventStep, "cs-demo-ui 1.14.0"}, {kEventWait, "Steam isn't running. Start Steam first."}});
    std::vector<WindowRow> rows = ProgressRows(view, "CS2");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].mark == RowMark::Busy);
    CHECK(rows[0].text == "Steam isn't running. Start Steam first.");

    view.Apply({kEventInstalled, "Added the HUD until the game closes."});
    rows = ProgressRows(view, "CS2");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].text == "Starting CS2");
    view.Apply({kEventHistoryReading, "Reading the whole demo while CS2 starts."});
    view.Apply({kEventRunning, "CS2 is running."});
    rows = ProgressRows(view, "CS2");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].text == "CS2 is loading the demo");
    CHECK(rows[0].mark == RowMark::Busy);
    CHECK(rows[1].text == "Reading the whole demo");
    CHECK(rows[1].mark == RowMark::Busy);

    // Once the HUD runs, one row stands for the steps; what's still going on or went wrong stays.
    view.Apply({kEventHud, "The HUD is running in CS2."});
    view.Apply({kEventWarning, "The panel can't show hits: this CS2 needs a newer cs-demo-ui."});
    rows = ProgressRows(view, "CS2");
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].text == "HUD running in CS2");
    CHECK(rows[1].text == "Reading the whole demo");
    CHECK(rows[2].mark == RowMark::Warning);

    view.Apply({kEventHistoryReady, "Read the whole demo in 14 s."});
    view.Apply({kEventClosed, "CS2 closed. Removing the HUD."});
    rows = ProgressRows(view, "CS2");
    REQUIRE(rows.size() == 3);
    CHECK(rows[1].mark == RowMark::Warning);
    CHECK(rows.back().text == "Removing the HUD");

    view.Apply({kEventClean, "CS2 is back to normal."});
    view.Apply({kEventSummary, "Your first shots in this demo (each burst's first, warmup left out):"});
    view.Apply({kEventSummary, "  46 first shots: 31 accurate (67%)"});
    view.Apply({kEventRecordings, "Saved the startmovie recording to D:\\clips: a."});
    view.Finish(0);
    rows = OutcomeRows(view, "CS2", false);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].mark == RowMark::Done);
    CHECK(rows[0].text == "CS2 is back to normal.");
    CHECK(SummaryRows(view) ==
          std::vector<std::string>{"Your first shots in this demo (each burst's first, warmup left out):",
                                   "46 first shots: 31 accurate (67%)"});
    CHECK(view.hasRecordings);
    CHECK_FALSE(NeedsCleanup(view));
    CHECK(view.log.size() == 13);
    CHECK_FALSE(view.hasScore);
}

TEST_CASE("window: the score leads the summary, its numbers stay out of the log") {
    SessionView view;
    view.Apply({kEventSummary, "Your first shots in this demo (each burst's first, warmup left out):"});
    view.Apply({kEventPractise, "  One thing to practise: wait."});
    view.Apply({kEventBreakdown, "11 too early, 4 kept moving, 0 in the air"});
    view.Apply({kEventPooled, "  Your last 5 other demos together: 58% accurate of 212 first shots."});
    view.Apply({kEventScore, "31 46 2 123 212 5 your"});
    REQUIRE(view.hasScore);
    CHECK(view.score.accurate == 31);
    CHECK(view.score.firstShots == 46);
    CHECK(view.score.tagged == 2);
    CHECK(view.score.owner == "your");
    CHECK(ScorePercent(view.score.accurate, view.score.firstShots) == 67);
    CHECK(ScorePercent(123, 212) == 58);
    CHECK(ScorePercent(1, 8) == 13);
    CHECK(view.breakdown == "11 too early, 4 kept moving, 0 in the air");
    CHECK(view.log.size() == 3);
    CHECK(SummaryRows(view) ==
          std::vector<std::string>{
              "Your first shots in this demo (each burst's first, warmup left out):", "One thing to practise: wait.",
              "Your last 5 other demos together: 58% accurate of 212 first shots."});

    WindowScore score;
    CHECK_FALSE(ParseScore("", &score));
    CHECK_FALSE(ParseScore("31 46", &score));
    CHECK_FALSE(ParseScore("47 46 0 0 0 0 your", &score));
    CHECK_FALSE(ParseScore("0 0 0 0 0 0 your", &score));
}

TEST_CASE("window: refusals, stops and what's left behind") {
    SessionView refused = Feed({{kEventRefused, "Not starting: demo not found: C:\\x.dem"}});
    refused.Finish(1);
    std::vector<WindowRow> rows = OutcomeRows(refused, "CS2", false);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].mark == RowMark::Problem);
    CHECK(rows[0].text == "Demo not found: C:\\x.dem");
    CHECK(ProgressRows(Feed({{kEventRefused, "Error: hud-csgo.dll is missing next to hud-launcher.exe."}}), "CS:GO")[0]
              .text == "hud-csgo.dll is missing next to hud-launcher.exe.");

    SessionView blocked = Feed({{kEventRunning, "CS2 is running"},
                                {kEventRefused, "Error: Windows Smart App Control blocked server.dll."},
                                {kEventClosed, "CS2 closed. Cleaning up."},
                                {kEventClean, "Clean: no cs-demo-ui files or lines are left in C:\\cs2."}});
    blocked.Finish(1);
    rows = OutcomeRows(blocked, "CS2", false);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].mark == RowMark::Problem);
    CHECK(rows[0].text == "Windows Smart App Control blocked server.dll.");

    SessionView stopped =
        Feed({{kEventWait, "CS2 is already open. Close it first."}, {kEventStep, "Stopped before CS2 started."}});
    CHECK(stopped.wait.empty());
    stopped.Finish(1);
    rows = OutcomeRows(stopped, "CS2", false);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].text == "Stopped before CS2 started.");

    SessionView left = Feed({{kEventRunning, "CS2 is running"},
                             {kEventQuestion, "CS2 is still open, so the HUD can't be removed. Close CS2?"}});
    CHECK_FALSE(left.question.empty());
    left.Apply({kEventNotClean, "The HUD couldn't be removed: server.dll is in use"});
    CHECK(left.question.empty());
    left.Finish(2);
    CHECK(NeedsCleanup(left));
    CHECK(OutcomeRows(left, "CS2", false)[0].mark == RowMark::Problem);

    SessionView cleanup = Feed({{kEventClean, "CS2 is back to normal."}});
    cleanup.Finish(0);
    CHECK(OutcomeRows(cleanup, "CS2", true)[0].text == "CS2 is back to normal.");

    SessionView failed = Feed({{kEventRunning, "CS2 is running"}});
    failed.Finish(3);
    CHECK(OutcomeRows(failed, "CS2", false)[0].text == "Stopped with an error: see Details.");
}

#ifdef _WIN32
TEST_CASE("window: recent demos, newest first, once each") {
    std::vector<std::wstring> demos = ParseRecent(
        "\xEF\xBB\xBF"
        "C:\\a.dem\r\nC:\\b.dem\n\nc:\\A.DEM\n");
    REQUIRE(demos.size() == 2);
    CHECK(demos[0] == L"C:\\a.dem");
    AddRecent(&demos, L"C:\\B.dem");
    CHECK(demos == std::vector<std::wstring>{L"C:\\B.dem", L"C:\\a.dem"});
#else
TEST_CASE("window: recent demos, newest first, once each (Linux paths keep their case)") {
    std::vector<std::wstring> demos = ParseRecent(
        "\xEF\xBB\xBF"
        "/d/a.dem\r\n/d/b.dem\n\n/d/a.dem\n/d/A.dem\n");
    REQUIRE(demos.size() == 3);
    CHECK(demos[0] == L"/d/a.dem");
    AddRecent(&demos, L"/d/b.dem");
    CHECK(demos == std::vector<std::wstring>{L"/d/b.dem", L"/d/a.dem", L"/d/A.dem"});
#endif
    for (int i = 0; i < 8; i++) {
        AddRecent(&demos, L"C:\\" + std::to_wstring(i) + L".dem");
    }
    CHECK(demos.size() == kRecentDemos);
    CHECK(demos[0] == L"C:\\7.dem");
    CHECK(ParseRecent(FormatRecent(demos)) == demos);
}

TEST_CASE("window: the map from a demo's first bytes") {
    // CS2: "PBDEMS2\0", two offsets, then DEM_FileHeader (1), tick 0, size, and CDemoFileHeader with map_name (5).
    std::string header =
        "\x0A\x04"
        "abcd"
        "\x10\x01"
        "\x2A\x09"
        "de_mirage";
    std::string cs2 =
        std::string("PBDEMS2\0", 8) + std::string(8, '\0') + std::string("\x01\x00", 2) + (char)header.size() + header;
    CHECK(DemoMapName(cs2) == "de_mirage");
    std::string compressed = cs2;
    compressed[16] = 1 | 64;
    CHECK(DemoMapName(compressed).empty());
    CHECK(DemoMapName(cs2.substr(0, 20)).empty());

    std::string csgo(1056, '\0');
    csgo.replace(0, 8, std::string("HL2DEMO\0", 8));
    csgo.replace(536, 10, "de_inferno");
    csgo.replace(796, 4, "csgo");
    CHECK(DemoMapName(csgo) == "de_inferno");

    CHECK(MapDisplayName("de_mirage") == "Mirage");
    CHECK(MapDisplayName("cs_office") == "Office");
    CHECK(MapDisplayName("aim_map_v2") == "Map v2");
    CHECK(MapDisplayName("").empty());
}
