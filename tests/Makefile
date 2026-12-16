# The unit tests on Linux, under ASan and UBSan as on Windows. `make` builds and runs them. Tests of the Windows
# launcher's session code (session, csgo_session, launcher_status, gameinfo_session, kills) need Windows and stay out.

CXX ?= g++
CXXFLAGS = -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wno-switch \
		   -Wno-unknown-pragmas -DHUD_MINIMAL=1
P = ../plugin/cs2-server-plugin
INCLUDE_DIRS = -I. -I./deps/doctest -I./deps/doctest/doctest -I$(P) -I../shared -I../launcher/core -I../launcher/src \
			   -I$(P)/deps/imgui

TEST_FILES = test_main.cpp replay.cpp index_dump.cpp test_maths.cpp test_frame_stage.cpp test_velocity.cpp \
			 test_weapon.cpp test_panel_model.cpp test_speed_history.cpp test_panel_layout.cpp test_launcher_core.cpp \
			 test_hud_keys.cpp test_recovery.cpp test_shots.cpp test_tally.cpp test_playback.cpp test_history.cpp \
			 test_player_clock.cpp test_hits.cpp test_fields.cpp test_shot_index.cpp test_follow.cpp test_game_shot.cpp \
			 test_csv.cpp test_settings.cpp test_window.cpp
SRC_FILES = $(addprefix $(P)/,hud_follow.cpp hud_fields.cpp hud_shot_index.cpp hud_kills.cpp hud_panel_model.cpp \
			hud_speed_history.cpp hud_panel_layout.cpp hud_settings.cpp hud_recovery.cpp hud_game_shot.cpp \
			hud_fire_bullets.cpp hud_live_shot.cpp hud_shots.cpp hud_tally.cpp hud_playback.cpp hud_hits.cpp \
			hud_history_file.cpp hud_history_store.cpp hud_player_clock.cpp hud_csv_rows.cpp hud_velocity.cpp \
			hud_weapon.cpp hud_keys.cpp) \
			$(addprefix ../launcher/core/,command_line.cpp config.cpp demo_kind.cpp events.cpp recent.cpp \
			window_model.cpp history_cache.cpp journal.cpp vdf.cpp player.cpp status.cpp summary.cpp) \
			../shared/gameinfo_session.cpp ../shared/text.cpp ../shared/posix_files.cpp

.PHONY: test clean

test: tests
	./tests

tests: $(TEST_FILES) $(SRC_FILES)
	$(CXX) $(CXXFLAGS) $(INCLUDE_DIRS) -o $@ $(TEST_FILES) $(SRC_FILES)

clean:
	rm -f tests
