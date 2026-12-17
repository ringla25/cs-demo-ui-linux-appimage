#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "command_line.h"
#include "config.h"
#include "demo_kind.h"
#include "history_cache.h"
#include "journal.h"
#include "vdf.h"

TEST_CASE("journal round trip") {
    Journal journal;
    journal.gameRoot = "C:\\Users\\Zoë\\cs2\tcopy\\";
    journal.gameinfoBefore = "bfcb4f96";

    Journal parsed;
    std::string error;
    REQUIRE(ParseJournal(SerializeJournal(journal), &parsed, &error));
    CHECK(parsed.gameRoot == journal.gameRoot);
    CHECK(parsed.gameinfoBefore == journal.gameinfoBefore);
    CHECK(SerializeJournal(journal).find('\t') == std::string::npos);
}

TEST_CASE("a journal an earlier launcher wrote still parses") {
    Journal journal;
    std::string error;
    REQUIRE(
        ParseJournal("cs-demo-ui session journal 1\n"
                     "session 20261103-120000-42\n"
                     "game_root C:\\\\Users\\\\Zoë\\\\cs2 copy\\\\\n"
                     "gameinfo_before bfcb4f96\n"
                     "gameinfo_after 0123abcd\n"
                     "inserted_line \\t\\t\\tGame\\tcsgo/cs_demo_ui\\t// cs-demo-ui session 20261103-120000-42\n"
                     "plugin_sha256 ff00\n",
                     &journal, &error));
    CHECK(journal.gameRoot == "C:\\Users\\Zoë\\cs2 copy\\");
    CHECK(journal.gameinfoBefore == "bfcb4f96");
}

TEST_CASE("journal parsing rejects other files") {
    Journal journal;
    std::string error;
    CHECK_FALSE(ParseJournal("", &journal, &error));
    CHECK_FALSE(ParseJournal("hello\nsession 1\n", &journal, &error));
    CHECK_FALSE(ParseJournal("cs-demo-ui session journal 1\nsession 1\n", &journal, &error));
    CHECK(ParseJournal("cs-demo-ui session journal 1\r\ngame_root D:\\cs2\r\nfuture_key x\r\n", &journal, &error));
    CHECK(journal.gameRoot == "D:\\cs2");
}

TEST_CASE("Steam libraries holding CS2, new and old libraryfolders.vdf") {
    const char* modern = R"("libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"label"		""
		"apps"
		{
			"228980"		"426716476"
		}
	}
	"1"
	{
		"path"		"D:\\SteamLibrary" // games drive
		"apps"
		{
			"730"		"64883410531"
		}
	}
})";
    VdfNode root;
    std::string error;
    REQUIRE(ParseVdf(modern, &root, &error));
    std::vector<std::string> libraries = FindSteamLibraries(root, "730");
    REQUIRE(libraries.size() == 1);
    CHECK(libraries[0] == "D:\\SteamLibrary");

    const char* old = "\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\"1\"\n\t\"1\"\t\"E:\\\\Games\"\n}\n";
    REQUIRE(ParseVdf(old, &root, &error));
    libraries = FindSteamLibraries(root, "730");
    REQUIRE(libraries.size() == 1);
    CHECK(libraries[0] == "E:\\Games");
}

TEST_CASE("appmanifest installdir and broken VDF") {
    VdfNode root;
    std::string error;
    REQUIRE(ParseVdf(
        "\"AppState\"\n{\n\t\"appid\"\t\t\"730\"\n\t\"installdir\"\t\t\"Counter-Strike Global Offensive\"\n}\n", &root,
        &error));
    const VdfNode* state = FindVdfChild(root, "appstate");
    REQUIRE(state != nullptr);
    const VdfNode* folder = FindVdfChild(*state, "InstallDir");
    REQUIRE(folder != nullptr);
    CHECK(folder->value == "Counter-Strike Global Offensive");

    CHECK_FALSE(ParseVdf("\"a\"\n{\n\"b\" \"c\"\n", &root, &error));
    CHECK_FALSE(ParseVdf("\"a\" \"unterminated", &root, &error));
    CHECK_FALSE(ParseVdf("}", &root, &error));
}

TEST_CASE("command lines split like the MSVC runtime") {
    std::vector<std::wstring> arguments = SplitCommandLine(
        L"\"C:\\Program Files\\cs2.exe\" -insecure +playdemo \"C:\\my demos\\a.dem\" a\\\\\"b c\" d\\e");
    REQUIRE(arguments.size() == 6);
    CHECK(arguments[0] == L"C:\\Program Files\\cs2.exe");
    CHECK(arguments[1] == L"-insecure");
    CHECK(arguments[3] == L"C:\\my demos\\a.dem");
    CHECK(arguments[4] == L"a\\b c");
    CHECK(arguments[5] == L"d\\e");
}

TEST_CASE("quoting round-trips through splitting") {
    std::vector<std::wstring> samples = {
        L"plain", L"with space", L"", L"quote\"inside", L"trailing\\", L"C:\\path with\\slash\\", L"back\\\\\"slash"};
    std::wstring commandLine = L"prog.exe";
    for (const std::wstring& sample : samples) {
        commandLine += L" " + QuoteArgument(sample);
    }
    std::vector<std::wstring> arguments = SplitCommandLine(commandLine);
    REQUIRE(arguments.size() == samples.size() + 1);
    for (size_t i = 0; i < samples.size(); i++) {
        CHECK(arguments[i + 1] == samples[i]);
    }
    CHECK(QuoteArgument(L"C:\\demos\\a.dem", true) == L"\"C:\\demos\\a.dem\"");
}

TEST_CASE("-insecure must be its own argument") {
    CHECK(HasArgument(L"cs2.exe -novid -insecure", L"-insecure"));
    CHECK(HasArgument(L"\"C:\\x\\cs2.exe\" -insecure +playdemo \"a b.dem\"", L"-insecure"));
    CHECK_FALSE(HasArgument(L"cs2.exe -novid", L"-insecure"));
    CHECK_FALSE(HasArgument(L"cs2.exe -INSECURE", L"-insecure"));
    CHECK_FALSE(HasArgument(L"cs2.exe +playdemo \"C:\\x -insecure\\a.dem\"", L"-insecure"));
    CHECK_FALSE(HasArgument(L"\"C:\\-insecure\\cs2.exe\"", L"-insecure"));
    CHECK_FALSE(HasArgument(L"C:\\-insecure", L"-insecure"));
}

TEST_CASE("the command line CS2 starts with") {
    std::wstring commandLine =
        Cs2CommandLine(L"C:\\Program Files\\cs2.exe", L"C:\\my demos\\a.dem", {L"-sw", L"x y"}, true);
    CHECK(commandLine ==
          L"\"C:\\Program Files\\cs2.exe\" -insecure -novid +cl_demo_predict 2 +playdemo "
          L"\"C:\\my demos\\a.dem\" -sw \"x y\"");
    CHECK(HasArgument(commandLine, kInsecure));
    std::vector<std::wstring> arguments = SplitCommandLine(commandLine);
    REQUIRE(arguments.size() == 9);
    CHECK(arguments[6] == L"C:\\my demos\\a.dem");
    CHECK(arguments[8] == L"x y");
    CHECK(Cs2CommandLine(L"cs2.exe", L"a.dem", {}, false) == L"\"cs2.exe\" -insecure -novid +playdemo \"a.dem\"");
    CHECK(Cs2CommandLine(L"cs2.exe", L"a.dem", {L"+cl_demo_predict", L"0"}, true) ==
          L"\"cs2.exe\" -insecure -novid +playdemo \"a.dem\" +cl_demo_predict 0");
    CHECK(Cs2CommandLine(L"cs2.exe", L"a.dem", {L"+CL_Demo_Predict", L"0"}, true) ==
          L"\"cs2.exe\" -insecure -novid +playdemo \"a.dem\" +CL_Demo_Predict 0");
    CHECK(Cs2CommandLine(L"cs2.exe", L"a.dem", {L"+cl_demo_predict 1"}, true) ==
          L"\"cs2.exe\" -insecure -novid +playdemo \"a.dem\" \"+cl_demo_predict 1\"");
    CHECK(SetsConvar({L"+cl_demo_predict_x", L"1"}, kDemoPredict) == false);
    CHECK(SetsConvar({L"-sw", L"+cl_demo_predict"}, kDemoPredict));
}

TEST_CASE("CS:GO command line") {
    std::wstring commandLine = CsgoCommandLine(L"D:\\csgo legacy\\csgo.exe", L"C:\\my demos\\a.dem", {L"-sw", L"x y"});
    CHECK(commandLine ==
          L"\"D:\\csgo legacy\\csgo.exe\" -insecure -novid +playdemo \"C:\\my demos\\a.dem\" -sw \"x y\"");
    CHECK(HasArgument(commandLine, kInsecure));
}

TEST_CASE("which game a demo is for") {
    std::string source1(kDemoHeaderBytes, '\0');
    source1.replace(0, 8, std::string("HL2DEMO\0", 8));
    source1.replace(kDemoGameFolderOffset, 4, "csgo");
    CHECK(DemoGameOf(source1) == DemoGame::Csgo);
    CHECK(DemoGameOf(source1.substr(0, kDemoHeaderBytes - 1)) == DemoGame::Unknown);
    source1.replace(kDemoGameFolderOffset, 5, "csgox");
    CHECK(DemoGameOf(source1) == DemoGame::OtherSource1);
    source1.replace(kDemoGameFolderOffset, 5, std::string("tf\0\0\0", 5));
    CHECK(DemoGameOf(source1) == DemoGame::OtherSource1);
    CHECK(DemoGameOf(std::string("PBDEMS2\0\x10\x20", 10)) == DemoGame::Cs2);
    CHECK(DemoGameOf("PBDEMS2") == DemoGame::Unknown);
    CHECK(DemoGameOf("") == DemoGame::Unknown);
    CHECK(DemoGameOf(std::string(2000, 'x')) == DemoGame::Unknown);
}

TEST_CASE("demo paths must be basic Latin") {
    CHECK(IsBasicLatin(L"C:\\demos\\navi-vs-falcons m1.dem"));
    CHECK_FALSE(IsBasicLatin(L"C:\\Users\\Zo\u00eb\\a.dem"));
    CHECK_FALSE(IsBasicLatin(L"C:\\\u0434\u0435\u043c\u043e\\a.dem"));
}

TEST_CASE("hud-launcher.ini") {
    LauncherConfig config = ParseLauncherConfig(
        "\xEF\xBB\xBF# comment\r\n; other comment\r\nGame = \"D:\\cs2 copy\"\r\nbroken line\r\nother = "
        "1\r\nPLAYER=off\r\n");
    CHECK(config.game == "D:\\cs2 copy");
    CHECK(config.player == "off");
    CHECK(config.recordings.empty());
    CHECK(ParseLauncherConfig("game=C:\\a\ngame = C:\\b\n").game == "C:\\b");
    CHECK(ParseLauncherConfig("recordings = D:\\clips").recordings == "D:\\clips");
    CHECK(ParseLauncherConfig("csgo = D:\\csgo legacy").csgo == "D:\\csgo legacy");
    CHECK(ParseLauncherConfig("csgo = D:\\csgo legacy").game.empty());
}

TEST_CASE("Linux recordings folder") {
    CHECK(LinuxRecordingsFolder("", "/home/a", "") == "/home/a/Videos/cs-demo-ui");
    CHECK(LinuxRecordingsFolder("~/clips", "/home/a", "") == "/home/a/clips");
    CHECK(LinuxRecordingsFolder("/mnt/clips", "/home/a", "") == "/mnt/clips");
    std::string dirs =
        "# "
        "user-dirs\nXDG_MUSIC_DIR=\"$HOME/Muzika\"\nXDG_VIDEOS_DIR=\"$HOME/"
        "\xD0\x92\xD0\xB8\xD0\xB4\xD0\xB5\xD0\xBE\"\n";
    CHECK(LinuxRecordingsFolder("", "/home/a", dirs) == "/home/a/\xD0\x92\xD0\xB8\xD0\xB4\xD0\xB5\xD0\xBE/cs-demo-ui");
    CHECK(LinuxRecordingsFolder("", "/home/a", "XDG_VIDEOS_DIR=\"/data/video\"\n") == "/data/video/cs-demo-ui");
    // A relative or broken value: the default.
    CHECK(LinuxRecordingsFolder("", "/home/a", "XDG_VIDEOS_DIR=\"video\"\n") == "/home/a/Videos/cs-demo-ui");
}

TEST_CASE("Steam launch options around the command") {
    std::vector<std::string> command = {"/run/entry", "--", "/cs2.sh", "+playdemo", "a b.dem"};
    CHECK(WithSteamLaunchOptions("", command) == command);
    CHECK(WithSteamLaunchOptions("  ", command) == command);
    std::vector<std::string> wrapped = WithSteamLaunchOptions("gamemoderun %command% -vulkan", command);
    REQUIRE(wrapped.size() == 4 + command.size());
    CHECK(wrapped[0] == "/bin/sh");
    CHECK(wrapped[2] == "gamemoderun \"$@\" -vulkan");
    CHECK(wrapped[4] == "/run/entry");
    CHECK(wrapped.back() == "a b.dem");
    CHECK(WithSteamLaunchOptions("-novid -fullscreen", command)[2] == "\"$@\" -novid -fullscreen");
    CHECK(WithSteamLaunchOptions("A=1 %command% %command%", command)[2] == "A=1 \"$@\" \"$@\"");
    CHECK(ParseLauncherConfig("steam_options = off\n").steamOptions == "off");
}

TEST_CASE("history cache: one file per demo version, the newest few kept") {
    const std::wstring demo = L"C:\\demos\\furia-vs-natus-vincere-m1-ancient.dem";
    const std::string reader = "2989ded44360a1f1108d529cb1ed5396f2942e51092227be776047985ea70103";
    std::wstring name = HistoryFileName(demo, 461318231, 1000, reader);
    CHECK(name.size() == std::wstring(L"furia-vs-natus-vincere-m1-ancient-").size() + 16 + 8);
    CHECK(name.rfind(L"furia-vs-natus-vincere-m1-ancient-", 0) == 0);
    CHECK(name.substr(name.size() - 8) == L".hudhist");
    CHECK(HistoryFileName(L"c:\\DEMOS\\furia-vs-natus-vincere-m1-ancient.dem", 461318231, 1000, reader) == name);
    std::string upperReader = reader;
    for (char& c : upperReader) {
        c = (char)toupper((unsigned char)c);
    }
    CHECK(HistoryFileName(demo, 461318231, 1000, upperReader) == name);
    CHECK(HistoryFileName(demo, 461318232, 1000, reader) != name);
    CHECK(HistoryFileName(demo, 461318231, 1001, reader) != name);
    CHECK(HistoryFileName(L"C:\\other\\furia-vs-natus-vincere-m1-ancient.dem", 461318231, 1000, reader) != name);
    CHECK(HistoryFileName(demo, 461318231, 1000, std::string(64, '0')) != name);
    CHECK(HistoryFileName(L"D:\\x\\my demo (1).DEM", 1, 1, reader).rfind(L"my_demo__1_-", 0) == 0);
    CHECK(HistoryFileName(L"match.dem", 1, 1, reader).rfind(L"match-", 0) == 0);

    const uint64_t hour = 36000000000ULL;
    std::vector<HistoryCacheEntry> entries = {
        {L"a-1.hudhist", 10 * hour},
        {L"b-2.hudhist", 20 * hour},
        {L"c-3.hudhist", 30 * hour},
        {L"d-4.hudhist", 40 * hour},
        {L"e-5.hudhist", 50 * hour},
        {L"f-6.hudhist", 60 * hour},
        {L"old.hudhist.partial", 59 * hour},
        {L"new.hudhist.partial", 61 * hour - 1},
        {L"notes.txt", 1},
    };
    std::vector<std::wstring> removed = HistoryFilesToRemove(entries, 3, L"a-1.hudhist", 61 * hour);
    std::vector<std::wstring> expected = {L"old.hudhist.partial", L"b-2.hudhist", L"c-3.hudhist", L"d-4.hudhist"};
    CHECK(removed == expected);
    CHECK(HistoryFilesToRemove({{L"a-1.hudhist", 1}}, 5, L"z.hudhist", 2).empty());
}