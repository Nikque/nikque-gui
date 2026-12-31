// The app with the main engine: the lines the engine writes and what becomes of the requests. The engine is this
// program started again with "--engine": it writes back the lines it reads that begin with '!' (without the '!').
#include <windows.h>

#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <share.h>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "app.h"
#include <aclapi.h>
#include "form.h"
#include "lang.h"
#include "paths.h"

using namespace ng;

static int failures = 0;
#define CHECK(c)                                                              \
	do {                                                                      \
		if (!(c)) {                                                           \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
			++failures;                                                       \
		}                                                                     \
	} while (0)

static std::wstring self;
static std::wstring src_dir;  // the folder of the sources (the first argument)

// A temporary folder of this run, made in the one of the system and set as TMP and TEMP, which the engines started by
// the tests get too: runs side by side, and the files an earlier run left, do not meet. It is removed at the end of
// the run. Empty (and said) when it
// cannot be made, or when it is too long for the names the tests make in it (MAX_PATH).
static std::wstring run_temp_folder()
{
	std::wstring base(32768, L'\0');
	const DWORD n = GetTempPathW(static_cast<DWORD>(base.size()), base.data());
	if (n == 0 || n >= base.size()) {
		std::printf("no temporary folder\n");
		return {};
	}
	base.resize(n);
	if (base.back() != L'\\') base += L'\\';
	for (unsigned k = 0; k < 100; ++k) {
		const std::wstring dir = base + L"ng-app-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(k) + L"\\";
		if (dir.size() + 64 > MAX_PATH) {
			std::printf("the temporary folder is too long for this test (%zu letters): %ls\n", base.size(), base.c_str());
			return {};
		}
		if (CreateDirectoryW(dir.c_str(), nullptr)) {
			SetEnvironmentVariableW(L"TMP", dir.c_str());
			SetEnvironmentVariableW(L"TEMP", dir.c_str());
			return dir;
		}
		if (GetLastError() != ERROR_ALREADY_EXISTS) break;
	}
	std::printf("the temporary folder of the run cannot be made in %ls\n", base.c_str());
	return {};
}

static std::unique_ptr<App> make_app()
{
	auto a = std::make_unique<App>();
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	a->exe_dir_ = a->temp_dir_ = tmp;
	a->ini_path_ = a->temp_dir_ + L"\\ng-app-test.ini";
	a->show_eval_ = false;
	a->backward_ = false;
	return a;
}

// the main engine: this program, writing back what it is given ("--engine read": and keeping the rest in a file)
static void start_engine(App &a, const wchar_t *args = L"--engine")
{
	EngineSlot &s = a.eng_[0];
	s.generation = 1;
	s.alive = s.proc.start(self, args, a.temp_dir_, a.hwnd_, WM_ENGINE, engine_tag(0, 1), nullptr);
	s.loaded = true;
	CHECK(s.alive);
}

// the file of the lines an engine started with "--engine read" has read, but those it writes back
static std::wstring engine_read_file()
{
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	return std::wstring(tmp) + L"ng-app-test-read.txt";
}

static std::string engine_read()
{
	std::string text;
	if (FILE *f = _wfsopen(engine_read_file().c_str(), L"rb", _SH_DENYNO)) {
		for (int c; (c = std::fgetc(f)) != EOF;) text += static_cast<char>(c);
		std::fclose(f);
	}
	return text;
}

// the engine writes `lines`, then a line that ends them (the answer to a probe); the app reads them all
static void feed(App &a, const std::string &lines)
{
	a.eng_[0].probe_id = kMaxRequestId - 1;
	a.eng_[0].proc.send(lines + "!@cancel id=" + std::to_string(kMaxRequestId - 1) + " state=none\n");
	const ULONGLONG end = GetTickCount64() + 10000;
	while (a.eng_[0].probe_id && GetTickCount64() < end) {
		MSG m{};
		while (PeekMessageW(&m, a.hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a.on_engine(m.wParam, m.lParam);
		Sleep(1);
	}
	CHECK(a.eng_[0].probe_id == 0);
}

// the values of the book are asked before the rest, a position at a time
static void answer_values(App &a)
{
	while (const int id = a.values_id_) feed(a, "!@end id=" + std::to_string(id) + " ms=0\n");
}

static bool logged(const App &a, const std::wstring &text)
{
	for (const auto &l : a.log_)
		if (l.find(text) != std::wstring::npos) return true;
	return false;
}

// the messages the app posts to itself (after the lines of an engine are read), as the window would take them
static void pump_app(App &a)
{
	MSG m{};
	while (PeekMessageW(&m, a.hwnd_, WM_APP + 2, WM_APP + 63, PM_REMOVE)) a.proc(a.hwnd_, m.message, m.wParam, m.lParam);
}

// the position has been looked up in the book file (the file is open then)
static bool peeked(App &a, const Position &p)
{
	const ULONGLONG end = GetTickCount64() + 10000;
	while (GetTickCount64() < end && !a.cache_.get(p).book_peeked) {
		pump_app(a);
		Sleep(1);
	}
	return a.cache_.get(p).book_peeked;
}

// the search engine (role 1): this program too
static void start_search_engine(App &a)
{
	EngineSlot &s = a.eng_[1];
	s.generation = 1;
	s.alive = s.proc.start(self, L"--engine", a.temp_dir_, a.hwnd_, WM_ENGINE, engine_tag(1, 1), nullptr);
	s.loaded = true;
	CHECK(s.alive);
}

// the only request asked of the main engine (0 if none or more)
static int only_request(const App &a)
{
	return a.requests_.size() == 1 ? a.requests_.begin()->first : 0;
}

// "book reduce X Y" of a script: the positions kept and removed are counted first (book reducecount, from the initial
// position), then the book command runs from the initial position; its result line gives the numbers in the log.
static void test_reduce_script()
{
	auto a = make_app();
	start_engine(*a);
	a->game_.play(parse_square("f5"));
	std::wstring err;
	CHECK(a->script_command("book reduce 2 4", 1, &err));
	const int id = only_request(*a);
	CHECK(id != 0);
	feed(*a, "!@end id=" + std::to_string(id) + " kept=6 removed=1541 positions=1547 ms=0\n");
	pump_app(*a);
	CHECK(a->learning_ && a->learn_cmd_ == "book reduce 2 4");
	CHECK(a->ini_.get("learn", "last_start") == Position{}.to_board_string() && a->ini_.get("learn", "last_moves").empty());
	feed(*a, "!Book reduce 2 4: walk...\rBook reduce 2 4: 6 positions kept, 1541 removed\n!echo: \"M" +
	             std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(!a->learning_);
	CHECK(logged(*a, lang::f("reduce.done", {L"6", L"1,541", L"2", L"4"})));
	CHECK(a->game_.cursor() == 1);  // the game shown stays

	// from the position shown ("here")
	CHECK(a->script_command("book reduce 1 3 here", 1, &err));
	const int here = only_request(*a);
	CHECK(here != 0);
	feed(*a, "!@end id=" + std::to_string(here) + " kept=2 removed=4 positions=6 ms=0\n");
	pump_app(*a);
	CHECK(a->learning_ && a->learn_cmd_ == "book reduce 1 3" && a->ini_.get("learn", "last_moves") == "f5");
	a->learning_ = false;
}

// "book deviate2 2 4 export <file> ends" of a script (as the window of the book menu): the command goes to the main
// engine from the position shown, its result line gives the number of lines in the log, and the analyses of the book
// stay (the book does not change). The words are checked first.
static void test_deviate_export()
{
	auto a = make_app();
	start_engine(*a);
	a->game_.play(parse_square("f5"));
	std::wstring err;
	const std::wstring file = a->temp_dir_ + L"\\ng-export.txt";
	// a main engine that has not said it has the export (an older one would expand the book): nothing is sent
	CHECK(!a->eng_[0].exports);
	CHECK(!a->script_command("book deviate2 2 4 export " + narrow(file) + " ends", 1, &err) && !a->learning_);
	// the answer to the first "stop id=<n>" says it: "@cancel id=<n> state=none export=1"
	a->eng_[0].probe_id = 42;
	a->eng_[0].proc.send("!@cancel id=42 state=none export=1\n");
	for (const ULONGLONG end = GetTickCount64() + 10000; a->eng_[0].probe_id && GetTickCount64() < end; Sleep(1)) {
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->eng_[0].probe_id == 0 && a->eng_[0].exports);
	CHECK(a->script_command("book deviate2 2 4 export " + narrow(file) + " ends", 1, &err));
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book deviate2 2 4 export ") && a->learn_cmd_.ends_with(" ends"));
	CHECK(a->ini_.get("learn", "last_command").empty());  // (not a learning to go on with)
	a->cache_.get(a->game_.now()).values_done = true;
	feed(*a, "!Book deviate2 2 4 export ends...finished: 7 lines written (x)\n!echo: \"M" + std::to_string(a->learn_end_id_) +
	             "\" is not on or off; ignored\n");
	CHECK(!a->learning_);
	CHECK(logged(*a, lang::f("devexp.written", {L"7", file})));
	CHECK(logged(*a, lang::t("devexp.ended").substr(0, 5)) && !logged(*a, lang::t("learn.ended").substr(0, 5)));  // (not "learning")
	CHECK(a->cache_.get(a->game_.now()).values_done);

	// leaf when the kind is left out; a position out of the book
	CHECK(a->script_command("book deviate 1 2 export " + narrow(file), 1, &err));
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book deviate 1 2 export ") && a->learn_cmd_.ends_with(" leaf"));
	feed(*a, "!Book deviate 1 2 export leaf...finished: the position is not in the book, 0 lines written (x)\n!echo: \"M" +
	             std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(!a->learning_);
	CHECK(logged(*a, lang::f("devexp.notinbook", {file})));

	// a name with spaces in "..." (as the files of edax and tool), with or without the kind: the engine is given a name
	// without spaces (it reads a name up to a space)
	const std::wstring dir = a->temp_dir_ + L"\\ng dir sp";
	CreateDirectoryW(dir.c_str(), nullptr);
	const std::wstring spaced = dir + L"\\ng export.txt";
	for (const std::string kind : {" all", ""}) {
		CHECK(a->script_command("book deviate2 2 4 export \"" + narrow(spaced) + "\"" + kind, 1, &err));
		const std::string head = "book deviate2 2 4 export ", tail = kind.empty() ? " leaf" : kind;
		CHECK(a->learning_ && a->learn_cmd_.starts_with(head) && a->learn_cmd_.ends_with(tail));
		CHECK(a->learn_cmd_.size() > head.size() + tail.size() &&
		      a->learn_cmd_.substr(head.size(), a->learn_cmd_.size() - head.size() - tail.size()).find(' ') == std::string::npos);
		feed(*a, "!Book deviate2 2 4 export" + tail + "...finished: 3 lines written (x)\n!echo: \"M" +
		             std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
		CHECK(!a->learning_);
		CHECK(logged(*a, lang::f("devexp.written", {L"3", spaced})));
	}

	for (const char *bad : {"book deviate4 2 4 export x.txt", "book deviate2 2 4 export x.txt some", "book deviate2 2 export x.txt",
	                        "book deviate 2 70 export x.txt", "book deviate2 2 255 export x.txt", "book deviate2 2 4 export",
	                        "book deviate2 2 4 expand x.txt", "book deviate2 2 4 export a b.txt ends", "book deviate2 2 4 export \"a b.txt ends",
	                        "book deviate2 2 4 export \"a b.txt\"ends", "book deviate2 2 4 export \"a b.txt\" ends more",
	                        "book deviate2 2 4 export \"\" ends"})
		CHECK(!a->script_command(bad, 1, &err));
	CHECK(!a->learning_);
}

// An export of the lines of book deviate that ends without its end marker (here the main engine ends in the middle of
// it; stopping it ends it so too) leaves nothing for the next command: that one is a learning to go on with, said as a
// learning, and the analyses of the book go after it.
static void test_export_then_learning()
{
	auto a = make_app();
	start_engine(*a);
	a->eng_[0].exports = true;
	CHECK(a->start_deviate_export("deviate2", 2, 4, "ends", a->temp_dir_ + L"\\ng-export.txt"));
	CHECK(a->learning_ && a->learn_keeps_book_);
	a->on_engine(engine_tag(0, 1), true);  // (the engine has ended)
	CHECK(!a->learning_);
	a->eng_[0].alive = true;  // (started again)
	a->start_learning("book deviate 2 4");
	CHECK(a->learning_ && a->ini_.get("learn", "last_command") == "book deviate 2 4");
	CHECK(logged(*a, lang::f("learn.started", {L"book deviate 2 4"})));
	a->cache_.get(a->game_.now()).values_done = true;
	feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(!a->learning_);
	CHECK(logged(*a, lang::t("learn.ended").substr(0, 5)));
	CHECK(!a->cache_.get(a->game_.now()).values_done);  // (the book has changed)
}

// The lines of best moves to a file (book bestlines ... file=): the command goes to the main engine from the position
// shown, and its answer gives the numbers in the log.
static void test_best_export()
{
	auto a = make_app();
	start_engine(*a, L"--engine read");
	a->game_.play(parse_square("f5"));
	const std::wstring file = a->temp_dir_ + L"\\ng-best.txt";
	CHECK(a->start_best_export(2, 30, "follow", "all", file));
	const int id = only_request(*a);
	CHECK(id != 0 && a->requests_[id].kind == Request::BestExport && logged(*a, lang::f("best.started", {file})));
	feed(*a, "!@end id=" + std::to_string(id) + " written=3 lines=2 incomplete_ends=1\n");
	CHECK(a->requests_.empty() && logged(*a, lang::f("best.written", {L"3", file, L"2", L"1"})));
	const std::string got = engine_read();
	CHECK(got.find("play f5\nbook bestlines id=" + std::to_string(id) + " loss=2 depth=30 solved=follow which=all file=\"") !=
	      std::string::npos);
	// no line written: newedax makes no file then, which the log does not say was written
	DeleteFileW(file.c_str());
	CHECK(a->start_best_export(2, 30, "follow", "all", file));
	const int id0 = only_request(*a);
	feed(*a, "!@end id=" + std::to_string(id0) + " written=0 lines=0 incomplete_ends=0\n");
	CHECK(a->requests_.empty() && logged(*a, lang::f("best.none", {file})) &&
	      !logged(*a, lang::f("best.written", {L"0", file, L"0", L"0"})));
	// an engine that makes the file, empty: as written
	FILE *empty = nullptr;
	if (_wfopen_s(&empty, file.c_str(), L"wb") == 0 && empty) fclose(empty);
	CHECK(a->start_best_export(2, 30, "follow", "all", file));
	const int id1 = only_request(*a);
	feed(*a, "!@end id=" + std::to_string(id1) + " written=0 lines=0 incomplete_ends=0\n");
	CHECK(a->requests_.empty() && logged(*a, lang::f("best.written", {L"0", file, L"0", L"0"})));
	DeleteFileW(file.c_str());
	// a learning started, or the engine gone, while the windows were open: nothing is sent
	a->learning_ = true;
	CHECK(!a->start_best_export(0, 60, "stop", "all", file) && a->requests_.empty());
	a->learning_ = false;
	a->eng_[0].alive = false;
	CHECK(!a->start_best_export(0, 60, "stop", "all", file) && a->requests_.empty());
}

// While the main engine reads its book it has not said yet whether it has the export (its answer to the first
// "stop id=" comes after the book): a script is told so, not that the engine is an old one.
static void test_export_while_loading()
{
	auto a = make_app();
	start_engine(*a);
	a->eng_[0].loaded = false;
	a->eng_[0].probe_id = 77;  // (as start_engines sends it)
	std::wstring err;
	CHECK(!a->script_command("book deviate2 2 4 export x.txt ends", 1, &err) && !a->learning_);
	CHECK(err == lang::t("devexp.loading"));
	a->eng_[0].loaded = true;
	a->eng_[0].probe_id = 0;  // (an engine that answered without the export)
	CHECK(!a->script_command("book deviate2 2 4 export x.txt ends", 1, &err) && err == lang::t("devexp.old_engine"));
}

// An engine without book reduce (v4.5.5-nikque.19, newedax.4) answers the count with a warning: nothing is done, and
// the log says which engines have it. A position out of the book is not reduced either.
static void test_reduce_unknown()
{
	auto a = make_app();
	start_engine(*a);
	std::wstring err;
	CHECK(a->script_command("book reduce 2 4", 1, &err));
	const int id = only_request(*a);
	CHECK(id != 0);
	feed(*a, "!\n!WARNING: Unknown book command: \"book reducecount id=" + std::to_string(id) + " x=2 y=4\"\n");
	pump_app(*a);
	CHECK(!a->learning_);
	CHECK(a->requests_.empty());
	CHECK(logged(*a, L"nikque.20"));
	CHECK(!a->script_waiting());

	CHECK(a->script_command("book reduce 2 4 here", 1, &err));
	const int out = only_request(*a);
	feed(*a, "!@end id=" + std::to_string(out) + " kept=6 removed=0 positions=6 notinbook=1 ms=0\n");
	pump_app(*a);
	CHECK(!a->learning_ && a->requests_.empty());
	CHECK(!a->script_command("book reduce 2", 1, &err));
	CHECK(!a->script_command("book reduce 2 255", 1, &err));
	CHECK(!a->script_command("book reduce 2 4 here 1", 1, &err));
	CHECK(a->requests_.empty());
}

// The count of book reduce goes when the background work is stopped (while it counts, or after its answer before it
// is taken) and when the engines start again: no book command follows it, and a script waits no longer.
static void test_reduce_stopped()
{
	for (int k = 0; k < 3; ++k) {
		auto a = make_app();
		start_engine(*a);
		std::wstring err;
		CHECK(a->script_command("book reduce 2 4", 1, &err));
		const int id = only_request(*a);
		CHECK(id != 0);
		const std::string end = "!@end id=" + std::to_string(id) + " kept=6 removed=1541 positions=1547 ms=0\n";
		if (k == 0) {
			a->stop_background();
			CHECK(a->requests_.empty() && a->stopped_.count(id));  // the engine is asked to stop it
			feed(*a, end);
		} else {
			feed(*a, end);
			if (k == 1) {
				a->stop_background();
			} else {
				a->stop_engines();
				start_engine(*a);
			}
		}
		pump_app(*a);
		CHECK(!a->learning_);
		CHECK(a->reduce_.state == App::ReduceJob::None);
		CHECK(!a->script_waiting());
		CHECK(logged(*a, lang::t("reduce.stopped")));
		a->learning_ = false;
	}
}

// A damaged book (a link to a square already taken, a link back to the same position) is not counted: nothing is done.
static void test_reduce_damaged()
{
	auto a = make_app();
	start_engine(*a);
	std::wstring err;
	CHECK(a->script_command("book reduce 0 0", 1, &err));
	const int id = only_request(*a);
	feed(*a, "!@error id=" + std::to_string(id) + " damaged=1\n!@end id=" + std::to_string(id) + " error=1\n");
	pump_app(*a);
	CHECK(!a->learning_ && a->requests_.empty() && !a->script_waiting());
	CHECK(logged(*a, lang::f("reduce.damaged", {lang::t("reduce.at.initial")})));
	a->learning_ = false;
}

// The count of book reduce says in the log where it counts from; a count that removes nothing, a position out of the
// book and one deeper than the book change nothing, and the log says so with the place.
static void test_reduce_results()
{
	auto a = make_app();
	start_engine(*a);
	a->game_.play(parse_square("f5"));
	const std::wstring initial = lang::t("reduce.at.initial"), here = lang::t("reduce.at.here");
	struct Case {
		const char *command, *answer;
		std::wstring counting, result;
	};
	const Case cases[] = {
		{"book reduce 2 4", " kept=1547 removed=0 positions=1547", lang::f("reduce.counting", {initial, L"2", L"4"}),
		 lang::f("reduce.nothing", {initial, L"2", L"4", lang::number(1547)})},
		{"book reduce 1 3 here", " kept=0 removed=0 positions=6 notinbook=1", lang::f("reduce.counting", {here, L"1", L"3"}),
		 lang::f("reduce.notinbook", {here})},
		{"book reduce 2 4 here", " kept=0 removed=0 positions=6 deep=1", lang::f("reduce.counting", {here, L"2", L"4"}),
		 lang::f("reduce.deep", {here})},
	};
	for (const Case &c : cases) {
		std::wstring err;
		CHECK(a->script_command(c.command, 1, &err));
		const int id = only_request(*a);
		CHECK(id != 0);
		CHECK(logged(*a, c.counting));
		feed(*a, "!@end id=" + std::to_string(id) + c.answer + " ms=0\n");
		pump_app(*a);
		CHECK(!a->learning_ && a->requests_.empty() && !a->script_waiting());
		CHECK(a->reduce_.state == App::ReduceJob::None);
		CHECK(logged(*a, c.result));
	}
}

// The count of book reduce has come, but meanwhile a learning has started or the main engine has gone: book reduce is
// not done, and the log says why.
static void test_reduce_not_run()
{
	for (const bool gone : {false, true}) {
		auto a = make_app();
		start_engine(*a);
		std::wstring err;
		CHECK(a->script_command("book reduce 2 4", 1, &err));
		const int id = only_request(*a);
		CHECK(id != 0);
		feed(*a, "!@end id=" + std::to_string(id) + " kept=6 removed=1541 positions=1547 ms=0\n");
		if (gone) a->eng_[0].alive = false;
		else a->learning_ = true;
		pump_app(*a);
		CHECK(a->reduce_.state == App::ReduceJob::None && a->learn_cmd_ != "book reduce 2 4");
		CHECK(logged(*a, lang::f("reduce.not_run", {lang::t(gone ? "learn.no_engine" : "learn.busy")})));
		a->learning_ = false;
	}
}

// The missing lines of the book tab become jobs of the learning queue: from the start of the game shown up to the
// position of the line, book store, then the command of the stage base with X and Y. The queue runs them one after
// another and says when it has ended.
static void test_learn_queue()
{
	auto a = make_app();
	start_engine(*a);
	a->game_.play(parse_square("f5"));
	a->base_ = "deviate2";
	a->loss_x_ = 3;
	a->loss_y_ = 5;
	a->queue_missing();  // no missing line: nothing is put in
	CHECK(a->learn_queue_.empty());
	MissingLine one, two;
	one.moves = {parse_square("d6")};
	two.moves = {parse_square("f6"), parse_square("e6")};
	a->missing_.pos = key_of(a->game_.now());  // (the list of the position shown)
	a->missing_.lines = {one, two};
	a->queue_missing();
	CHECK(a->learn_queue_.size() == 2);
	const std::string command = "book store\nbook deviate2 3 5";
	for (const auto &j : a->learn_queue_)
		CHECK(j.command == command && j.start.to_board_string() == Position{}.to_board_string());
	CHECK(a->learn_queue_.size() == 2 && a->learn_queue_[0].moves == "f5d6" && a->learn_queue_[1].moves == "f5f6e6");
	CHECK(logged(*a, lang::f("queue.added", {L"2", L"2", L"book deviate2 3 5"})));
	CHECK(!a->learning_);  // (put in only)
	a->queue_running_ = true;
	a->next_in_queue();
	CHECK(a->learning_ && a->learn_cmd_ == "book store/book deviate2 3 5" && a->learn_queue_.size() == 1);
	CHECK(a->ini_.get("learn", "last_moves") == "f5d6");
	feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(a->learning_ && a->learn_queue_.empty() && a->ini_.get("learn", "last_moves") == "f5f6e6");
	feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(!a->learning_ && !a->queue_running_);
	CHECK(logged(*a, lang::t("queue.done")));
	// started without the main engine (the menu, a script): nothing starts, which would be learning for ever (the
	// commands not sent, no end coming), and the jobs stay
	auto b = make_app();
	b->learn_queue_.push_back({Position{}, "f5", "book store"});
	int asked = 0;
	b->message_hook_ = [&](const std::wstring &, UINT) {
		++asked;
		return IDOK;
	};
	b->on_command(cmd::QueueStart);
	CHECK(!b->learning_ && !b->queue_running_ && b->learn_queue_.size() == 1 && asked == 0);
	CHECK(b->status_ == lang::t("learn.no_engine"));
	std::wstring err;
	CHECK(!b->script_command("learn start", 1, &err) && err == lang::t("learn.no_engine"));
	CHECK(!b->learning_ && !b->queue_running_ && b->learn_queue_.size() == 1);
	b->queue_running_ = true;
	b->next_in_queue();
	CHECK(!b->learning_ && !b->queue_running_ && b->learn_queue_.size() == 1);
}

// The settings of book learning in config.ini go to the main engine as commands, in the order of the window; an empty
// value (the engine's own setting) and one that cannot be read are left out.
static void test_learn_options()
{
	auto a = make_app();
	CHECK(a->learn_options_commands() == "book-expand-tasks auto\n");  // (test_expand_tasks_empty)
	a->ini_.set("learn_options", "book-store-tasks", "4");
	a->ini_.set("learn_options", "book-expand-tasks", "auto");
	a->ini_.set("learn_options", "book-seed", "12x");
	a->ini_.set("learn_options", "book-save-interval", "1234567890");  // (more than 9 figures)
	a->ini_.set("learn_options", "book-reproducible", "on");
	a->ini_.set("learn_options", "book-store-auto-save", "off");
	a->ini_.set("learn_options", "book-merge-auto-save", "");
	CHECK(a->learn_options_commands() == "book-expand-tasks auto\nbook-store-tasks 4\nbook-reproducible on\nbook-store-auto-save off\n");
}

// The number of leaves expanded at once left empty: "auto" is sent, for an engine told nothing expands one after the
// other; but a value that the user gave in the files of the engine stays.
static void test_expand_tasks_empty()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"ng-engine-files";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	CHECK(make_dir(dir) && make_dir(dir + L"\\bin"));
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(dir));
		a->ini_.set(sec, "exe", "bin\\engine.exe");
	}
	const std::string sent = "book-expand-tasks auto\n";
	CHECK(a->learn_options_commands() == sent);
	a->ini_.set("learn_options", "book-expand-tasks", "3x");  // (not read)
	CHECK(a->learn_options_commands() == sent);
	a->ini_.set("learn_options", "book-expand-tasks", "");
	for (const std::wstring &file : {dir + L"\\bin\\config.ini", dir + L"\\edax.ini"}) {
		for (const char *text : {"level = 18\nbook-expand-tasks = 4\n", "\xEF\xBB\xBF" "book-expand-tasks=1", "# a note\r\nSet Book Expand_Tasks = auto  # note\r\n",
		                         "book-expand-tasks\t2\r\n"}) {
			CHECK(write_file(file, text));
			CHECK(a->learn_options_commands().empty());
		}
		a->ini_.set("learn_options", "book-expand-tasks", "8");  // (the one of the window goes first)
		CHECK(a->learn_options_commands() == "book-expand-tasks 8\n");
		a->ini_.set("learn_options", "book-expand-tasks", "");
		for (const char *text : {"", "# book-expand-tasks = 4\n", "[learn_options]\r\nbook-expand-tasks=\r\n", "book-expand-tasks\n", "book-store-tasks = 4\n"}) {
			CHECK(write_file(file, text));
			CHECK(a->learn_options_commands() == sent);
		}
		CHECK(delete_file(file));
	}
	// sent to the engine: at once from the window, and nothing says that the value before stays in it
	start_engine(*a, L"--engine read");
	std::vector<std::wstring> texts(9);
	texts[0] = L"4";
	a->apply_learn_options(texts);
	texts[0].clear();
	a->apply_learn_options(texts);
	feed(*a, "");
	const std::string got = engine_read();
	const size_t four = got.find("book-expand-tasks 4\n");
	CHECK(four != std::string::npos && got.find(sent, four) != std::string::npos);
	CHECK(!logged(*a, L"book-expand-tasks"));
	// an engine that does not know it says so, and goes on
	feed(*a, "!WARNING: Unknown command: \"book-expand-tasks auto\"\n");
	CHECK(a->eng_[0].alive && !a->learning_);
	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// The learning settings changed while the main engine learns go to it when that learning has ended, before the next
// job of the queue (a learning in progress keeps its own); with no engine running they go when it starts. The log
// says when.
static void test_learn_options_later()
{
	std::vector<std::wstring> texts(9);
	{
		auto a = make_app();  // (no engine)
		texts[0] = L"4";
		a->apply_learn_options(texts);
		CHECK(a->ini_.get("learn_options", "book-expand-tasks") == "4");
		CHECK(logged(*a, lang::t("learnopt.at_start")) && !logged(*a, lang::t("learnopt.sent")));
	}
	auto a = make_app();
	start_engine(*a, L"--engine read");
	a->learn_queue_.push_back({Position{}, "f5", "book store"});
	a->learn_queue_.push_back({Position{}, "f5d6", "book deviate 2 4"});
	a->queue_running_ = true;
	a->next_in_queue();
	CHECK(a->learning_);
	texts[0].clear();
	texts[1] = L"3";
	a->apply_learn_options(texts);
	CHECK(a->ini_.get("learn_options", "book-store-tasks") == "3");
	CHECK(logged(*a, lang::t("learnopt.after_learning")) && !logged(*a, lang::t("learnopt.sent")));
	feed(*a, "");
	CHECK(engine_read().find("book-store-tasks") == std::string::npos);
	feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(a->learning_ && a->learn_queue_.empty());  // (the second job)
	feed(*a, "");
	const std::string got = engine_read();
	const size_t sent = got.find("book-store-tasks 3\n"), next = got.find("book deviate 2 4");
	CHECK(sent != std::string::npos && next != std::string::npos && sent < next);
	CHECK(logged(*a, lang::t("learnopt.sent")));
	feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
	CHECK(!a->learning_);
	feed(*a, "");
	CHECK(engine_read().find("book-store-tasks 3\n", sent + 1) == std::string::npos);  // (sent once)
	// while it does not learn: at once
	texts[1] = L"5";
	a->apply_learn_options(texts);
	feed(*a, "");
	CHECK(engine_read().find("book-store-tasks 5\n") != std::string::npos);
}

// A learning setting emptied (the engine's own setting) cannot be sent: the engine reads no option without a value and
// has no word for its own setting. The log says that the main engine keeps the value sent before until it starts again;
// a setting it was never sent says nothing.
static void test_learn_options_emptied()
{
	std::vector<std::wstring> texts(9);
	const std::wstring said = lang::f("learnopt.emptied", {L"book-store-tasks"});
	auto a = make_app();
	start_engine(*a, L"--engine read");
	texts[1] = L"3";
	a->apply_learn_options(texts);
	CHECK(logged(*a, lang::t("learnopt.sent")) && !logged(*a, said));
	texts[1].clear();
	texts[0] = L"2";
	a->apply_learn_options(texts);
	CHECK(logged(*a, said));
	feed(*a, "");
	const std::string got = engine_read();
	CHECK(got.find("book-store-tasks 3\n") != std::string::npos && got.find("book-expand-tasks 2\n") != std::string::npos);
	a->log_.clear();
	texts[0].clear();  // (book-expand-tasks: sent, emptied now)
	a->apply_learn_options(texts);
	CHECK(logged(*a, said));  // (book-expand-tasks has "auto" for it: test_expand_tasks_empty)
	auto b = make_app();  // (nothing sent to its engine)
	start_engine(*b);
	b->apply_learn_options(std::vector<std::wstring>(9));
	CHECK(logged(*b, lang::t("learnopt.sent")) && !logged(*b, said));
}

// The missing lines are those of the position they were asked for: once another position is shown (the list shown in
// the Book tab, then moves played in another tab) they are not put in the learning queue.
static void test_missing_other_position()
{
	auto a = make_app();
	start_engine(*a);
	a->game_.play(parse_square("f5"));
	MissingLine one;
	one.moves = {parse_square("d6")};
	a->missing_.pos = key_of(a->game_.now());
	a->missing_.lines = {one};
	a->game_.play(parse_square("d6"));
	a->queue_missing();
	CHECK(a->learn_queue_.empty());
	CHECK(a->status_ == lang::t("status.missing_none"));
	a->status_.clear();
	a->export_missing();  // (it ends before its save dialog)
	CHECK(a->status_ == lang::t("status.missing_none"));
	a->game_.go_to(1);  // (back to the position of the list)
	a->queue_missing();
	CHECK(a->learn_queue_.size() == 1 && a->learn_queue_[0].moves == "f5d6");
	// written as games, said in the log with the file, as the other exports; a file that cannot be opened the same
	const std::wstring file = a->temp_dir_ + L"ng-missing-test.txt", bad = a->temp_dir_ + L"ng-no-such-folder\\missing.txt";
	a->status_.clear();
	CHECK(a->write_missing(file));
	std::string text;
	CHECK(read_file(file, &text) && text == "f5d6\r\n" && logged(*a, lang::f("status.missing_written", {L"1", file})));
	CHECK(!a->write_missing(bad) && logged(*a, lang::f("status.missing_failed", {bad})) && a->status_ != lang::t("status.write_failed"));
	DeleteFileW(file.c_str());
}

// A line of the book analyses is written whole by another thread of the engine, while a line of the main thread
// (a warning, the result of a command) may be written in parts: the analysis line then comes after the first part.
static void test_mixed_lines()
{
	auto a = make_app();
	start_engine(*a);
	const PosKey key = key_of(a->game_.now());
	a->book_id_ = 51;
	a->requests_[51] = {Request::Book, key};
	a->eng_[0].ping_id = 7;
	feed(*a, "!@begin id=51 ply=0 turn=black moves=4 book=1\n"
	         "!@move id=51 sq=f5 book=1 value=3 level=4 lines=1 stage=2\n"
	         "!WARNING: @end id=51 ms=1\n"
	         "!echo: \"M7\" is not on or off; ignored\n");
	const PosInfo *info = a->cache_.peek(a->game_.now());
	CHECK(info && info->book_done);
	CHECK(a->book_id_ == 0);
	CHECK(a->requests_.empty());
	CHECK(a->eng_[0].ping_id == 0);

	// the first part of a line waits for its end, which may come later
	a->book_id_ = 52;
	a->requests_[52] = {Request::Book, key};
	a->cache_.get(a->game_.now()).book_done = false;
	feed(*a, "!{board:x; moves: [c3:-44]@move id=52 sq=d3 book=1 value=-3 level=4 lines=1 stage=5\n");
	feed(*a, "!@end id=52 ms=0\n!<g3:-47>}\n");
	info = a->cache_.peek(a->game_.now());
	CHECK(info && info->book_done && info->find(parse_square("d3"))->stage == 5);
	CHECK(logged(*a, L"{board:x; moves: [c3:-44]<g3:-47>}"));

	// an '@' that does not begin an analysis line ("@<word> id=<number>") stays in the line
	feed(*a, "!mail@begin id=x\n!a @move id=3x b\n");
	CHECK(logged(*a, L"mail@begin id=x"));
	CHECK(logged(*a, L"a @move id=3x b"));

	// nor an analysis line quoted in a warning (its words are not all "key=value")
	a->book_id_ = 53;
	a->requests_[53] = {Request::Book, key};
	a->cache_.get(a->game_.now()).book_done = false;
	feed(*a, "!WARNING: echo: \"@end id=53 ms=0\" is not on or off; ignored\n");
	CHECK(a->book_id_ == 53 && a->requests_.count(53));
	CHECK(logged(*a, L"WARNING: echo: \"@end id=53 ms=0\" is not on or off; ignored"));
}

// An engine reading an eval file not made for it (newedax.13 with the eval.dat of eval2 or of Edax 4.5) warns on its
// error output and goes on with a wrong evaluation: the app says so in the log (each time, with the engine's own line)
// and in the status line, and once in a box, after the lines are read (not while a script runs: it would stop it).
static void test_eval_mismatch()
{
	const std::string warning = "!\n!WARNING: data\\eval.dat has no weights for the extra groups of this build (EVAL_SLOTS 64): "
	                            "the evaluation is wrong; use the eval.dat of the release of this build\n";
	const std::wstring main_log = lang::f("log.eval_mismatch", {lang::t("engine.main")});
	{
		auto a = make_app();
		start_engine(*a);
		int asked = 0;
		std::wstring text;
		UINT flags = 0;
		a->message_hook_ = [&](const std::wstring &t, UINT f) {
			++asked;
			text = t;
			flags = f;
			return IDOK;
		};
		// another warning is only a line of the log
		feed(*a, "!WARNING: echo: something else\n");
		pump_app(*a);
		CHECK(asked == 0 && !logged(*a, main_log));
		feed(*a, warning);
		CHECK(asked == 0);  // (not while the lines of the engine are read)
		CHECK(logged(*a, main_log));
		CHECK(logged(*a, L"has no weights for the extra groups of this build (EVAL_SLOTS 64)"));
		CHECK(a->status_ == main_log);
		pump_app(*a);
		CHECK(asked == 1 && text == lang::f("warn.eval_mismatch", {lang::t("engine.main")}) && (flags & MB_ICONWARNING));
		// again (the engines started again): the log, but no second box
		const size_t lines = a->log_.size();
		feed(*a, warning);
		pump_app(*a);
		CHECK(asked == 1 && a->log_.size() > lines);
	}
	{  // while a script runs: the log and the status line only
		auto a = make_app();
		start_engine(*a);
		int asked = 0;
		a->message_hook_ = [&](const std::wstring &, UINT) {
			++asked;
			return IDOK;
		};
		a->script_wait_ = App::ScriptWait::Task;
		feed(*a, warning);
		pump_app(*a);
		CHECK(asked == 0 && logged(*a, main_log));
		a->script_wait_ = App::ScriptWait::None;
	}
	{  // the search engine too (each engine of the app reads the eval file its section names)
		auto a = make_app();
		start_search_engine(*a);
		a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
		const std::wstring search_log = lang::f("log.eval_mismatch", {lang::t("engine.search")});
		a->eng_[1].proc.send(warning);
		for (const ULONGLONG end = GetTickCount64() + 10000; !logged(*a, search_log) && GetTickCount64() < end; Sleep(1)) {
			MSG m{};
			while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
		}
		CHECK(logged(*a, search_log));
		pump_app(*a);
	}
}

// The book settings changed while the counts and the levels are coming: what came of them stays (they do not
// depend on the settings), and they come to their end.
static void test_settings_keep_counts()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = a->count_ = true;
	a->tab_ = Tab::Book;
	a->request_analysis();
	answer_values(*a);
	const int count = a->count_id_, levels = a->levels_id_;
	CHECK(count && levels);
	const std::string c = std::to_string(count), l = std::to_string(levels);
	feed(*a, "!@begin id=" + c + " ply=0 turn=black moves=4 book=1\n!@move id=" + c + " sq=d3 part=count positions=123\n!@level id=" + l +
	             " level=4 count=409494\n");
	a->base_ = "deviate2";
	a->request_analysis();
	CHECK(a->count_id_ == count && a->levels_id_ == levels);
	feed(*a, "!@end id=" + c + " ms=1\n!@end id=" + l + " positions=409494 ms=1\n");
	const PosInfo *info = a->cache_.peek(a->game_.now());
	CHECK(info && info->count_done && info->find(parse_square("d3"))->positions == 123);
	CHECK(info && info->levels_done && info->levels.size() == 1 && info->levels_positions == 409494);
	CHECK(info && !info->book_done && info->book_params == a->book_params());  // the values of the book: asked again
}

// The commands of a script and those typed are UTF-8; the engine reads them in the code page of the system. The last
// learning command is kept in config.ini as UTF-8.
static void test_command_letters()
{
	auto a = make_app();
	start_engine(*a);
	const std::wstring letters = acp(L"\u65e5\u672c\u8a9e") ? L"\u65e5\u672c\u8a9e" : L"sample";
	const std::wstring dir = L"D:\\ng-test\\" + letters + L"\\";
	const auto queued = acp(L"book save " + dir + L"queued.dat"), sent = acp(L"book save " + dir + L"sent.dat");
	std::wstring err;
	CHECK(a->script_command("learn book save " + narrow(dir) + "queued.dat", 1, &err));
	CHECK(!a->learn_queue_.empty() && queued && a->learn_queue_.back().command == *queued);
	CHECK(a->script_command("edax book save " + narrow(dir) + "sent.dat", 1, &err));
	CHECK(a->learning_ && sent && a->learn_cmd_ == *sent);
	CHECK(a->ini_.get("learn", "last_command") == narrow(L"book save " + dir + L"sent.dat"));
	a->learning_ = false;
	// a name in "..." (given as the engine can open it) and other letters: each in the code page once
	const auto mixed = acp(L"echo " + letters + L" " + dir + L"q.dat");
	CHECK(a->script_command("edax echo " + narrow(letters + L" \"" + dir + L"q.dat\""), 1, &err));
	CHECK(mixed && a->learn_cmd_ == *mixed);
	a->learning_ = false;
	// a letter the engine cannot read: the command is not given
	a->learn_queue_.clear();
	const auto paw = acp(L"book save D:\\\U0001F43E.dat");
	CHECK(a->script_command("learn book save D:\\\xF0\x9F\x90\xBE.dat", 1, &err) == paw.has_value());
	CHECK(a->learn_queue_.empty() == !paw.has_value());
	if (paw && !a->learn_queue_.empty()) CHECK(a->learn_queue_.back().command == *paw);
}

// An answer of a background analysis asked with other book settings is not taken for the settings of now.
static void test_old_settings()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	a->cache_.get(a->game_.now()).values_done = true;  // (the stages are asked)
	a->pump_graph();
	const int old = a->graph_id_;
	CHECK(old != 0);
	a->base_ = "deviate2";
	a->request_analysis();
	const int fresh = a->book_id_;
	CHECK(fresh != 0 && fresh != old);
	feed(*a, "!@begin id=" + std::to_string(old) + " ply=0 turn=black moves=4 book=1\n!@move id=" + std::to_string(old) +
	             " sq=f5 book=1 value=3 level=4 lines=1 stage=7\n!@end id=" + std::to_string(old) + " ms=1\n");
	const PosInfo *info = a->cache_.peek(a->game_.now());
	CHECK(info && !info->book_done);
	CHECK(info && info->find(parse_square("f5"))->stage != 7);
	feed(*a, "!@begin id=" + std::to_string(fresh) + " ply=0 turn=black moves=4 book=1\n!@move id=" + std::to_string(fresh) +
	             " sq=f5 book=1 value=3 level=4 lines=1 stage=3\n!@end id=" + std::to_string(fresh) + " ms=1\n");
	info = a->cache_.peek(a->game_.now());
	CHECK(info && info->book_done && info->find(parse_square("f5"))->stage == 3);
}

// The number of a request stopped is not given again before the end of its answer has come.
static void test_stopped_numbers()
{
	auto a = make_app();
	start_engine(*a);
	const int old = a->new_id();
	a->book_id_ = old;
	a->requests_[old] = {Request::Book, key_of(a->game_.now())};
	a->stop_main_analyses();
	int again = 0;
	for (int i = 0; i < kMaxRequestId && !again; ++i)  // every number once
		if (a->new_id() == old) again = 1;
	CHECK(!again);
	feed(*a, "!@cancel id=" + std::to_string(old) + "\n");
	for (int i = 0; i < kMaxRequestId && !again; ++i)
		if (a->new_id() == old) again = 1;
	CHECK(again);
}

// The main engine ending by itself takes its requests with it, as the other ways of closing it do.
static void test_engine_ended()
{
	auto a = make_app();
	const PosKey key = key_of(a->game_.now());
	a->graph_id_ = 41;
	a->missing_id_ = 42;
	a->book_id_ = 43;
	a->requests_[41] = {Request::Graph, key};
	a->requests_[42] = {Request::Missing, key};
	a->requests_[43] = {Request::Book, key};
	a->eng_[0].alive = true;
	a->on_engine(engine_tag(0, 0), true);
	CHECK(a->graph_id_ == 0 && a->missing_id_ == 0 && a->book_id_ == 0);
	CHECK(a->requests_.empty());
}

// An engine that cannot be sent a command any more is named in the log by its role (the tool, play and compare engines
// too, not as the search engine).
static void test_engine_lost_names()
{
	const char *const names[] = {"engine.main", "engine.search", "engine.tool", "engine.play", "engine.compare"};
	for (int role = 0; role < 5; ++role) {
		auto a = make_app();
		a->eng_[role].alive = true;  // (no process: the command cannot be written)
		a->send(role, "mode 3\n");
		CHECK(!a->eng_[role].alive);
		CHECK(logged(*a, lang::f("log.engine_lost", {lang::t(names[role])})));
	}
}

// An engine that has ended before a command could be written to it (here the tool engine, which ends at once as an
// engine without its eval file) is still taken as ended when the end of its output comes: the tool is not left busy.
static void test_engine_lost_then_ended()
{
	auto a = make_app();
	a->kind_ = EngineKind::Nikque18;  // (the default is newedax)
	a->ini_.set("nikque", "dir", narrow(a->temp_dir_));
	a->ini_.set("nikque", "exe", narrow(self));
	a->ini_.set("nikque", "eval", narrow(self));
	CHECK(a->start_tool("echo x", L"x") && a->tool_busy_);
	// (a command is written until it cannot be: the engine has ended; its end is not taken before the loop below)
	for (const ULONGLONG end = GetTickCount64() + 10000; a->eng_[2].alive && GetTickCount64() < end; Sleep(50))
		a->send(2, "echo y\n");
	CHECK(!a->eng_[2].alive && logged(*a, lang::f("log.engine_lost", {lang::t("engine.tool")})));
	for (const ULONGLONG end = GetTickCount64() + 5000; a->tool_busy_ && GetTickCount64() < end; Sleep(1)) {
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(!a->tool_busy_ && logged(*a, lang::t("tool.stopped").substr(0, 4)));
}

// The tool line of a script whose engine cannot start (here none is there) says so, not that a tool is running.
static void test_script_tool_not_started()
{
	auto a = make_app();
	std::wstring err;
	CHECK(!a->script_command("tool bench", 1, &err) && !a->tool_busy_);
	CHECK(err == lang::t("tool.not_started"));
	CHECK(logged(*a, lang::f("log.no_exe", {a->engine_dir()})) || logged(*a, lang::f("log.no_exe", {a->engine_exe()})));
}

// The script lines that start a job on the main engine say why it cannot start: book reduce while the count of another
// is not over (asked before, as the menu does), list book while it learns or without an engine.
static void test_script_busy_reasons()
{
	auto a = make_app();
	start_engine(*a);
	CHECK(a->reduce_book(2, 4, true, false));  // (its count in progress)
	std::wstring err;
	CHECK(!a->script_command("book reduce 1 3", 1, &err) && err == lang::t("reduce.busy"));
	a->learning_ = true;
	CHECK(!a->script_command("list book 0 60 100", 1, &err) && err == lang::t("learn.busy"));
	a->learning_ = false;
	a->eng_[0].alive = false;
	CHECK(!a->script_command("list book 0 60 100", 1, &err) && err == lang::t("learn.no_engine"));
}

// An engine is started only when its exe and its eval file are there (files, not folders), and the log says which one
// is missing: the main and search engines, the tool, play and compare engines alike.
static void test_engine_files()
{
	const std::wstring tmp = make_app()->temp_dir_;
	const std::wstring folder = tmp + L"ng-engine-folder", no_eval = tmp + L"ng-no-such-eval.dat";
	CreateDirectoryW(folder.c_str(), nullptr);
	DeleteFileW(no_eval.c_str());
	struct Case {
		std::wstring exe, eval, said;
	};
	const Case cases[] = {
		{folder, self, lang::f("log.no_exe", {folder})},      // a folder named as the exe
		{self, no_eval, lang::f("log.no_eval", {no_eval})},  // the eval file not there (this program as the exe)
		{self, folder, lang::f("log.no_eval", {folder})},    // a folder named as the eval file
	};
	for (const Case &c : cases) {
		auto a = make_app();
		for (const char *sec : {"nikque", "newedax"}) {
			a->ini_.set(sec, "dir", narrow(tmp));
			a->ini_.set(sec, "exe", narrow(c.exe));
			a->ini_.set(sec, "eval", narrow(c.eval));
		}
		a->start_engines();
		CHECK(!a->eng_[0].alive && !a->eng_[1].alive && logged(*a, c.said));
		a->log_.clear();
		CHECK(!a->start_tool("echo x", L"x") && !a->tool_busy_ && logged(*a, c.said));
		a->log_.clear();
		CHECK(!a->start_play_engine() && logged(*a, c.said));
		a->log_.clear();
		a->set_compare(true);
		CHECK(!a->compare_ && !a->eng_[4].alive && logged(*a, c.said));
	}
	RemoveDirectoryW(folder.c_str());
}

// "Recompute": the answers of the analyses stopped do not come to the positions cleared.
static void test_recompute()
{
	auto a = make_app();
	start_engine(*a);
	const PosKey key = key_of(a->game_.now());
	a->book_id_ = 81;
	a->graph_id_ = 82;
	a->requests_[81] = {Request::Book, key};
	a->requests_[82] = {Request::Graph, key};
	a->cache_.get(a->game_.now()).book_done = true;
	a->on_command(cmd::Recompute);
	feed(*a, "!@move id=81 sq=f5 book=1 value=55 stage=7\n!@end id=82 ms=1\n!@cancel id=81\n");
	const PosInfo *info = a->cache_.peek(a->game_.now());
	CHECK(info && !info->book_done && !info->find(parse_square("f5"))->in_book);
}

// The expected line of the move under the mouse is drawn on the board only when it is set so (off at first).
static void test_pv_on_board()
{
	auto a = make_app();
	a->show_eval_ = true;
	MoveEval *m = a->cache_.get(a->game_.now()).find(parse_square("f5"));
	m->searched = true;
	m->depth = 10;
	m->pv = {parse_square("f5"), parse_square("d6"), parse_square("c3")};
	a->hover_sq_ = parse_square("f5");
	CHECK(a->cell_view(parse_square("d6")).pv_num == 0);
	std::wstring err;
	CHECK(a->script_command("pv on", 1, &err));
	CHECK(a->cell_view(parse_square("d6")).pv_num == 1 && a->cell_view(parse_square("c3")).pv_num == 2);
	CHECK(a->script_command("pv off", 1, &err));
	CHECK(a->cell_view(parse_square("d6")).pv_num == 0);
}

// The values with two decimals: shown when it is set so and the engine gave them; a value of the book stays whole; the
// value that comes back from the next position keeps its decimals.
static void test_decimals()
{
	auto a = make_app();
	a->show_eval_ = true;
	a->use_book_ = false;
	a->decimals_ = false;
	const int f5 = parse_square("f5"), d6 = parse_square("d6");
	PosInfo &info = a->cache_.get(a->game_.now());
	for (auto &m : info.moves) {
		m.searched = true;
		m.depth = 10;
		m.score = 2;
		m.score_100 = m.sq == f5 ? 162 : 241;
	}
	CHECK(!a->cell_view(f5).value_100 && a->cell_view(f5).value == 2);
	std::wstring err;
	CHECK(a->script_command("decimals on", 1, &err) && a->decimals_);
	// (turned on: the positions searched without the decimals are searched again)
	CHECK(!a->cache_.get(a->game_.now()).find(f5)->searched);
	for (auto &m : a->cache_.get(a->game_.now()).moves) {
		m.searched = true;
		m.depth = 10;
		m.score = 2;
		m.score_100 = m.sq == f5 ? 162 : 241;
	}
	CHECK(a->cell_view(f5).value_100 == 162 && a->cell_view(f5).value == 2 && a->cell_view(f5).best);
	a->sort_col_ = Column::Value;
	a->sort_desc_ = true;
	CHECK(a->sorted_moves(a->cache_.get(a->game_.now())).back()->sq == f5);
	MoveEval *m = a->cache_.get(a->game_.now()).find(f5);
	m->in_book = true;
	m->book_value = 1;
	a->use_book_ = true;
	CHECK(!a->cell_view(f5).value_100 && a->cell_view(f5).value == 1);
	a->use_book_ = false;
	// the next position: its best value goes back to f5, with its sign changed
	a->game_.play(f5);
	for (auto &n : a->cache_.get(a->game_.now()).moves) {
		n.searched = true;
		n.depth = 9;
		n.score = n.sq == d6 ? -1 : -3;
		n.score_100 = n.sq == d6 ? -75 : -290;
	}
	const std::vector<LineEval> line = backward_line(a->game_, a->cache_, false, true);
	CHECK(line[1].best == -1 && line[1].best_100 == -75);
	CHECK(line[0].played_improved && line[0].played == 1 && line[0].played_100 == 75);
	CHECK(hundredths_text(162) == L"1.62" && hundredths_text(-30) == L"-0.30" && hundredths_text(5) == L"0.05" &&
	      hundredths_text(-1234) == L"-12.34" && hundredths_text(0) == L"0.00");
}

// The precision stages can be left out (heavy books): book moveinfo is asked without them, a book move shows its
// value without the level of the search; with them again, the position is asked again.
static void test_precision_off()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	std::wstring err;
	CHECK(a->script_command("precision off", 1, &err));
	a->request_analysis();
	answer_values(*a);
	const int off = a->book_id_;
	CHECK(off != 0 && a->requests_.count(off) && a->requests_[off].params.find("parts=umi") != std::string::npos &&
	      a->requests_[off].params.find("parts=stage") == std::string::npos);
	MoveEval *m = a->cache_.get(a->game_.now()).find(parse_square("f5"));
	m->searched = true;
	m->depth = 12;
	feed(*a, "!@begin id=" + std::to_string(off) + " ply=0 turn=black moves=4 book=1\n!@move id=" + std::to_string(off) +
	             " sq=f5 book=1 value=3 level=4 lines=10\n!@end id=" + std::to_string(off) + " ms=0\n");
	const CellView v = a->cell_view(parse_square("f5"));
	CHECK(v.has_value && v.value == 3 && v.stage == 0 && v.level == 0);
	CHECK(a->script_command("precision on", 1, &err));
	a->request_analysis();
	CHECK(a->book_id_ != 0 && a->book_id_ != off && a->requests_[a->book_id_].params.find("parts=stage") != std::string::npos);
}

// The position shown goes first: a point of the graph being computed for another position of the game is stopped
// while the position shown is not known (asked again later); one for the position shown becomes its request.
static void test_graph_yields()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	for (const char *mv : {"f5", "d6", "c3", "d3"}) a->game_.play(parse_square(mv));
	a->game_.go_to(0);
	a->request_analysis();
	answer_values(*a);
	const int first = a->book_id_;
	CHECK(first != 0);
	feed(*a, "!@begin id=" + std::to_string(first) + " ply=0 turn=black moves=4 book=1\n!@end id=" + std::to_string(first) + " ms=0\n");
	const int graph = a->graph_id_;  // a point of the graph, asked after the position shown
	CHECK(graph != 0 && a->requests_.count(graph) && a->requests_[graph].kind == Request::Graph);
	const PosKey graph_pos = graph ? a->requests_[graph].pos : PosKey{};
	a->game_.go_to(3);
	a->request_analysis();
	CHECK(a->graph_id_ != graph && a->stopped_.count(graph) && a->book_id_ != 0);
	// the point of the graph asked for the position shown is the answer of the position
	feed(*a, "!@cancel id=" + std::to_string(graph) + "\n");
	a->game_.go_to(0);
	a->request_analysis();
	a->pump_graph();
	const int g2 = a->graph_id_;
	CHECK(g2 != 0);
	for (int i = 0; g2 && i <= a->game_.size(); ++i)
		if (key_of(a->game_.at(i)) == a->requests_[g2].pos) a->game_.go_to(i);
	a->request_analysis();
	CHECK(a->book_id_ == g2 && a->graph_id_ == 0 && a->requests_[g2].kind == Request::Book);
	(void) graph_pos;
}

// With the precision stages the engine writes the rows of the book moves at the end of its answer, which may take
// minutes: the values are asked first, by themselves, and replace the values of the search at once; those of the other
// positions of the game come before their stages too. Without the stages the answer starts with them.
static void test_book_values_first()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->game_.go_to(0);
	MoveEval *m = a->cache_.get(a->game_.now()).find(parse_square("f5"));
	m->searched = true;
	m->score = 9;
	m->depth = 12;
	a->request_analysis();
	const int values = a->values_id_;
	CHECK(values != 0 && a->book_id_ == 0);  // (the analyses are done one after the other)
	CHECK(a->requests_.count(values) && a->requests_[values].kind == Request::Values);
	CHECK(a->cell_view(parse_square("f5")).value == 9);
	const std::string id = std::to_string(values);
	feed(*a, "!@begin id=" + id + " ply=0 turn=black moves=4 book=1\n!@move id=" + id + " sq=f5 book=1 value=3 level=4 lines=10\n!@end id=" + id + " ms=0\n");
	CHECK(a->values_id_ != values);
	CellView v = a->cell_view(parse_square("f5"));
	CHECK(v.has_value && v.value == 3);  // the book, while the stages are not known
	CHECK(a->cache_.get(a->game_.now()).values_done && !a->cache_.get(a->game_.now()).book_done);
	// the other positions: their values, and only then the stages
	CHECK(a->values_id_ != 0 && a->book_id_ == 0 && a->graph_id_ == 0);
	while (const int next = a->values_id_) {
		CHECK(a->book_id_ == 0 && a->requests_[next].kind == Request::Values && a->requests_[next].pos != key_of(a->game_.now()));
		feed(*a, "!@end id=" + std::to_string(next) + " ms=0\n");
	}
	const int book = a->book_id_;
	CHECK(book != 0 && a->requests_[book].kind == Request::Book && a->requests_[book].pos == key_of(a->game_.now()));
	const std::string bid = std::to_string(book);
	feed(*a, "!@move id=" + bid + " sq=f5 book=1 value=3 level=4 lines=10 stage=2 missing=0\n!@end id=" + bid + " ms=0\n");
	v = a->cell_view(parse_square("f5"));
	CHECK(v.value == 3 && v.stage == 2);
	CHECK(a->graph_id_ != 0 && a->requests_[a->graph_id_].kind == Request::Graph);
	// leaving the position stops its values
	a->cache_.clear_book();
	a->request_analysis();
	const int left = a->values_id_;
	CHECK(left != 0);
	a->game_.go_to(1);
	a->request_analysis();
	CHECK(a->stopped_.count(left) && a->values_id_ != 0 && a->values_id_ != left);
	CHECK(a->requests_[a->values_id_].pos == key_of(a->game_.now()));
	// a point of the graph for a position not known yet holds its values back: it is not taken for the position
	const int v3 = a->values_id_;
	feed(*a, "!@cancel id=" + std::to_string(left) + "\n");
	a->game_.go_to(2);
	a->graph_id_ = 77;
	a->requests_[77] = {Request::Graph, key_of(a->game_.now()), a->book_params()};
	a->request_analysis();
	CHECK(a->stopped_.count(77) && a->stopped_.count(v3) && a->graph_id_ == 0 && a->values_id_ != 0);
	// another position's list of missing leaves is stopped too
	a->stopped_.clear();
	a->requests_[78] = {Request::Missing, key_of(a->game_.at(0))};
	a->missing_id_ = 78;
	a->missing_.pos = key_of(a->game_.at(0));
	a->game_.go_to(3);
	a->request_analysis();
	CHECK(a->stopped_.count(78) && a->missing_id_ == 0);
}

// The book analyses as the main engine reads them: the position when it is another one, then each command with its
// number. The values of the positions of the game come first, then the rest of the position shown, then a point of the
// graph; the count of book reduce is from the initial position.
static void test_main_commands()
{
	auto a = make_app();
	start_engine(*a, L"--engine read");
	a->show_eval_ = a->use_book_ = a->count_ = true;
	a->tab_ = Tab::Book;
	a->selected_sq_ = parse_square("f5");  // (its missing leaves are asked)
	a->game_.play(parse_square("f5"));
	a->game_.go_to(0);
	const std::string s0 = "setboard " + a->game_.at(0).to_board_string() + "\n";
	const std::string s1 = "setboard " + a->game_.at(1).to_board_string() + "\n";
	const std::string params = a->book_params();
	auto id = [](int n) { return " id=" + std::to_string(n); };
	a->request_analysis();
	const int v0 = a->values_id_;
	feed(*a, "!@end" + id(v0) + " ms=0\n");
	const int v1 = a->values_id_;
	feed(*a, "!@end" + id(v1) + " ms=0\n");
	const int book = a->book_id_, count = a->count_id_, levels = a->levels_id_, best = a->best_id_, missing = a->missing_id_;
	feed(*a, "!@end" + id(book) + " ms=0\n");
	const int graph = a->graph_id_;
	std::wstring err;
	CHECK(a->script_command("book reduce 2 4", 1, &err));
	const int reduce = a->reduce_.id;
	feed(*a, "");  // (the engine has read them all)
	CHECK(v0 && v1 && book && count && levels && best && missing && graph && reduce);
	const std::string expected = s0 + "book moveinfo" + id(v0) + " parts=\n" + s1 + "book moveinfo" + id(v1) + " parts=\n" + s0 +
	                             "book moveinfo" + id(book) + " " + params + "\nbook moveinfo" + id(count) + " parts=count\n" +
	                             "book levels" + id(levels) + "\nbook bestlines" + id(best) + "\nbook missing" + id(missing) +
	                             " sq=f5 base=" + a->base_ + " stages=" + a->stages_ + " x=" + std::to_string(a->loss_x_) +
	                             " y=" + std::to_string(a->loss_y_) + " n=500\n" + s1 + "book moveinfo" + id(graph) + " " +
	                             params + "\n" + s0 + "book reducecount" + id(reduce) + " x=2 y=4\n";
	const std::string got = engine_read();
	CHECK(got == expected);
	if (got != expected) std::printf("read:\n%sexpected:\n%s", got.c_str(), expected.c_str());
}

// The engine reads no command before its book is read: the book analyses wait, and only the position shown then is
// asked (one that was left is not, and the commands do not fill the pipe of the engine).
static void test_requests_wait_for_book()
{
	auto a = make_app();
	start_engine(*a);
	a->eng_[0].loaded = false;
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	for (const char *mv : {"f5", "d6", "c3"}) {
		a->game_.play(parse_square(mv));
		a->request_analysis();
		a->pump_graph();
		CHECK(a->requests_.empty() && a->book_id_ == 0 && a->graph_id_ == 0);
	}
	a->book_bytes_ = 84;
	feed(*a, "");  // (the answer to the "stop id=" sent first: the book is read)
	CHECK(a->eng_[0].loaded);
	answer_values(*a);
	CHECK(a->book_id_ != 0 && a->requests_.count(a->book_id_) && a->requests_[a->book_id_].pos == key_of(a->game_.now()));
	CHECK(logged(*a, L"book を読み込みました") && logged(*a, L"（84 B）"));  // it is said, with the size of the book
	auto none = make_app();
	start_engine(*none);
	none->eng_[0].loaded = false;
	feed(*none, "");
	CHECK(logged(*none, L"book のファイルがありません"));
}

// a book file of the positions with the values given, written as a book of the engine writes it
struct FilePosition {
	Position pos;
	int value = 0;
	int level = 0;
	int leaf = kNoMove;      // on the position given
	int leaf_value = 0;
};
constexpr unsigned kFileLines = 300007;  // (three bytes in the form 2)
static void write_book_file(const std::wstring &path, const std::vector<FilePosition> &list, bool shuffled = false, int form = 1)
{
	std::vector<std::pair<u32, std::string>> rows;
	for (const FilePosition &f : list) {
		const BookBoard b = book_board(f.pos);
		const char leaf = static_cast<char>(f.leaf == kNoMove ? 65 : symmetric_square(f.leaf, b.symmetry));
		std::string r(form == 2 ? 23 : 40, '\0');
		std::memcpy(r.data(), &b.player, 8);
		std::memcpy(r.data() + 8, &b.opponent, 8);
		if (form == 2) {
			r[17] = static_cast<char>(f.level);
			r[18] = r[19] = r[20] = static_cast<char>(f.value);
			r[21] = static_cast<char>(f.leaf_value);
			r[22] = leaf;
			r.append(3, '\0');  // wins, draws, losses, then the lines
			for (unsigned v = kFileLines; v; v >>= 7) r.push_back(static_cast<char>((v & 0x7f) | (v >= 0x80 ? 0x80 : 0)));
		} else {
			std::memcpy(r.data() + 28, &kFileLines, 4);
			const short v = static_cast<short>(f.value);
			std::memcpy(r.data() + 32, &v, 2);
			std::memcpy(r.data() + 34, &v, 2);
			std::memcpy(r.data() + 36, &v, 2);
			r[39] = static_cast<char>(f.level);
			r.push_back(static_cast<char>(f.leaf_value));  // the leaf: its value, its move
			r.push_back(leaf);
		}
		rows.emplace_back(static_cast<u32>(book_hash(b.player, b.opponent) & 65535), std::move(r));
	}
	if (!shuffled) std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
	std::string out = form == 2 ? "NEDXBOOK" : "XADEKOOB";
	if (form == 2) {
		out.resize(64, '\0');
		out[8] = 2;
		out[10] = 64;
		out[16] = 4;
		out[17] = 5;
		out[18] = 1;
		const unsigned long long n = rows.size();
		std::memcpy(out.data() + 48, &n, 8);
	} else {
		out.resize(42, '\0');
		out[8] = 4;
		out[9] = 5;
		const unsigned n = static_cast<unsigned>(rows.size());
		std::memcpy(out.data() + 38, &n, 4);
	}
	for (const auto &[bucket, r] : rows) out += r;
	if (form == 2) {
		out += "BEND";
		out.resize(out.size() + 12, '\xff');
	}
	FILE *f = nullptr;
	CHECK(_wfopen_s(&f, path.c_str(), L"wb") == 0 && f);
	if (f) {
		fwrite(out.data(), 1, out.size(), f);
		fclose(f);
	}
}

// Positions are found in a book file of any size, in any of their symmetries; a position not in it is not found; a
// file not in the order of an engine, or of another form, is not used.
static void test_book_file()
{
	const std::wstring path = make_app()->temp_dir_ + L"ng-book-file-test.dat";
	std::vector<FilePosition> list;
	std::vector<Position> outside;
	std::unordered_set<u64> seen;
	unsigned seed = 12345;
	auto random = [&] { return seed = seed * 1103515245 + 12345, (seed >> 16) & 0x7fff; };
	for (int game = 0; list.size() < 30000 && game < 100000; ++game) {
		Position p;
		for (int ply = 0; ply < 30 && !p.game_over(); ++ply) {
			if (p.must_pass()) p = p.play(kPass);
			u64 m = p.moves();
			for (unsigned k = random() % std::popcount(m); k; --k) m &= m - 1;
			p = p.play(std::countr_zero(m));
			const BookBoard b = book_board(p);
			if (!seen.insert(b.player ^ std::rotl(b.opponent, 17)).second) continue;
			if (random() % 8 == 0) outside.push_back(p);
			else list.push_back({p, static_cast<int>(random() % 129) - 64, static_cast<int>(random() % 61)});
		}
	}
	BookFile file;
	for (const int form : {1, 2}) {
		write_book_file(path, list, false, form);
		CHECK(file.open(path));
		int wrong = 0;
		for (size_t k = 0; k < list.size(); k += 97) {
			const auto r = file.find(symmetric(list[k].pos, static_cast<int>(k % 8)));
			if (!r || r->value != list[k].value || r->level != list[k].level || r->lines != kFileLines) ++wrong;
		}
		CHECK(wrong == 0);
		wrong = 0;
		for (size_t k = 0; k < outside.size(); k += 13)
			if (file.find(outside[k])) ++wrong;
		CHECK(wrong == 0 && file.usable());
		file.close();
		write_book_file(path, list, true, form);
		CHECK(!file.open(path));
	}
	std::string other = "NEDXBOOK";
	other.resize(1000, '\0');
	FILE *f = nullptr;
	if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
		fwrite(other.data(), 1, other.size(), f);
		fclose(f);
	}
	CHECK(!file.open(path));
	DeleteFileW(path.c_str());
}

// While the main engine reads its book, the values come from the book file (the same as its lines: the value of the
// position after the move, with its sign changed, or the leaf); then they are the engine's, and a position it does
// not know any more is not kept from the file.
static void test_values_while_reading()
{
	auto a = make_app();
	const std::wstring path = a->temp_dir_ + L"ng-book-peek-test.dat";
	const Position start = Position{}.play(parse_square("f5"));  // (no two of its moves are the same by a symmetry)
	const int d6 = parse_square("d6"), f4 = parse_square("f4"), f6 = parse_square("f6");
	write_book_file(path, {{start, 0, 18, f6, 2}, {start.play(d6), -3, 21}});
	start_engine(*a);
	a->eng_[0].loaded = false;
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	a->game_.play(parse_square("f5"));
	// the search engine has given its own value
	MoveEval *m = a->cache_.get(start).find(d6);
	m->searched = true;
	m->score = 9;
	m->depth = 18;
	a->book_peek_.start(path, a->hwnd_, WM_BOOK_PEEK, ++a->book_peek_generation_);
	a->request_analysis();
	const ULONGLONG end = GetTickCount64() + 10000;
	while (GetTickCount64() < end && !a->cache_.get(start).book_peeked) {
		pump_app(*a);
		Sleep(1);
	}
	CHECK(a->cache_.get(start).book_peeked && a->cache_.get(start).in_book);
	CellView v = a->cell_view(d6);
	CHECK(v.has_value && v.value == 3 && v.level == 0);  // not the search's 9
	v = a->cell_view(f6);
	CHECK(v.has_value && v.value == 2);  // the leaf
	CHECK(!a->cell_view(f4).has_value);
	CHECK(!a->cache_.get(start).book_done);
	feed(*a, "");  // the engine has read its book
	answer_values(*a);
	const int id = a->book_id_;
	CHECK(id != 0 && !a->book_peek_.started());
	feed(*a, "!@begin id=" + std::to_string(id) + " ply=1 turn=white moves=3 book=1\n!@move id=" + std::to_string(id) +
	             " sq=d6 book=1 value=4 level=21 lines=9\n!@move id=" + std::to_string(id) + " sq=f6 book=0\n!@end id=" +
	             std::to_string(id) + " ms=0\n");
	CHECK(a->cell_view(d6).value == 4);
	CHECK(!a->cell_view(f6).has_value);
	DeleteFileW(path.c_str());
}

// A book saved before book correct or book leaf recalculate ended holds progress marks in the two upper bits of the
// level of its positions (Edax v4.5.5-nikque.29): its values are read from the file as those of a book without marks,
// in both forms.
static void test_values_marked_book()
{
	for (int form : {1, 2}) {
		auto a = make_app();
		const std::wstring path = a->temp_dir_ + L"ng-book-peek-marks.dat";
		const Position start = Position{}.play(parse_square("f5"));
		const int d6 = parse_square("d6"), f6 = parse_square("f6");
		write_book_file(path, {{start, 0, 18 | 0x80, f6, 2}, {start.play(d6), -3, 21 | 0x40}}, false, form);
		start_engine(*a);
		a->eng_[0].loaded = false;
		a->show_eval_ = a->use_book_ = true;
		a->count_ = false;
		a->game_.play(parse_square("f5"));
		a->book_peek_.start(path, a->hwnd_, WM_BOOK_PEEK, ++a->book_peek_generation_);
		a->request_analysis();
		const ULONGLONG end = GetTickCount64() + 10000;
		while (GetTickCount64() < end && !a->cache_.get(start).book_peeked) {
			pump_app(*a);
			Sleep(1);
		}
		CHECK(a->cache_.get(start).book_peeked && a->cache_.get(start).in_book);
		CellView v = a->cell_view(d6);
		CHECK(v.has_value && v.value == 3);
		v = a->cell_view(f6);
		CHECK(v.has_value && v.value == 2);  // the leaf
		a->book_peek_.stop();
		DeleteFileW(path.c_str());
	}
}

// What needs the values of the book does not wait for the rest of the analyses, and the values come while the engine
// cannot answer: a long job goes first (it is not stopped by moving the position) or the book is learning.
static void test_values_not_held_back()
{
	const int f5 = parse_square("f5"), d6 = parse_square("d6");
	const Position after = Position{}.play(f5);
	auto ready = [&] {
		auto a = make_app();
		start_engine(*a);
		a->show_eval_ = a->use_book_ = true;
		a->count_ = false;
		return a;
	};
	{  // the computer's opening move: the stages are not known yet
		auto a = ready();
		a->play_mode_ = PlayMode::HumanWhite;
		a->opening_ = Opening::BookBest;
		a->opening_until_ = 20;
		PosInfo &info = a->cache_.get(a->game_.now());
		info.values_done = true;
		MoveEval *m = info.find(f5);
		m->in_book = true;
		m->book_value = 1;
		a->com_think();
		CHECK(!a->com_waiting_book_ && a->com_book_move_ == f5);
		a->com_stop();
	}
	{  // an open node of the tree: its values go before the stages running for another position
		auto a = ready();
		a->tab_ = Tab::Tree;
		a->tree_sync();
		a->tree_open_.insert(std::vector<int>{f5});
		a->cache_.get(a->game_.now()).values_done = true;
		a->graph_id_ = 77;
		a->requests_[77] = {Request::Graph, key_of(a->game_.now()), a->book_params()};
		a->pump_graph();
		CHECK(a->stopped_.count(77) && a->graph_id_ == 0);
		CHECK(a->values_id_ != 0 && a->requests_[a->values_id_].kind == Request::Values && a->requests_[a->values_id_].pos == key_of(after));
	}
	{  // without the stages but with the umigame numbers: the end of the answer may be far too
		auto a = ready();
		a->precision_ = false;
		a->request_analysis();
		CHECK(a->values_id_ != 0);
	}
	{  // nothing that takes long: the answer is the values
		auto a = ready();
		a->precision_ = false;
		a->umi_ = UmiMode::Off;
		a->request_analysis();
		CHECK(a->values_id_ == 0 && a->book_id_ != 0);
	}
	{  // the list of missing leaves of another position stops, shown or not
		auto a = ready();
		a->precision_ = false;
		a->umi_ = UmiMode::Off;
		a->requests_[78] = {Request::Missing, key_of(after)};
		a->missing_id_ = 78;
		a->request_analysis();
		CHECK(a->stopped_.count(78) && a->missing_id_ == 0 && !a->missing_.asked);
	}
	auto a = ready();
	const std::wstring path = a->temp_dir_ + L"ng-book-held-test.dat";
	write_book_file(path, {{after, 0, 18}, {after.play(d6), -3, 21}});
	a->ini_.set(engine_section(a->kind_), "book", narrow(path));
	{  // a long job: nothing is asked behind it, the file is looked up, and the engine is asked after it
		a->requests_[90] = {Request::BestExport, key_of(Position{})};
		a->best_file_ = L"x";
		a->game_.play(f5);
		a->request_analysis();
		CHECK(a->book_id_ == 0 && a->values_id_ == 0 && a->count_id_ == 0);
		CHECK(peeked(*a, after));
		CHECK(a->cell_view(d6).has_value && a->cell_view(d6).value == 3);
		a->pump_graph();
		CHECK(a->values_id_ == 0 && a->graph_id_ == 0);
		feed(*a, "!@end id=90 written=1 lines=1 incomplete_ends=0\n");
		CHECK(!a->book_peek_.started());
		CHECK(a->values_id_ != 0 && a->requests_[a->values_id_].pos == key_of(after));
	}
	{  // learning: the same, from the book as it was saved
		auto b = ready();
		b->ini_.set(engine_section(b->kind_), "book", narrow(path));
		b->learning_ = true;
		b->game_.play(f5);
		b->request_analysis();
		CHECK(b->book_id_ == 0 && b->values_id_ == 0 && b->requests_.empty());
		CHECK(peeked(*b, after));
		CHECK(b->cell_view(d6).value == 3);
		b->book_peek_.stop();
	}
	DeleteFileW(path.c_str());
}

// The lookups of the book file end by themselves when the file cannot be used (here there is none): they are then not
// running. The app does not start them again for each position while the engine is busy (the file is the same).
static void test_book_peek_ended()
{
	const std::wstring missing = make_app()->temp_dir_ + L"ng-no-such-book.dat";
	DeleteFileW(missing.c_str());
	{
		BookPeek peek;
		peek.start(missing, nullptr, 0, 1);
		for (const ULONGLONG end = GetTickCount64() + 5000; peek.running() && GetTickCount64() < end;) Sleep(1);
		CHECK(!peek.running());
	}
	auto a = make_app();
	a->ini_.set(engine_section(a->kind_), "book", narrow(missing));
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	a->start_learning("book deviate 2 4");  // (the file is looked up while it learns)
	a->request_analysis();
	const unsigned generation = a->book_peek_generation_;
	Sleep(100);  // (the lookup has found no file)
	a->game_.play(parse_square("f5"));
	a->request_analysis();
	CHECK(a->book_peek_generation_ == generation);
	a->learning_ = false;
}

// The book file is not kept open while the main engine may replace it (a handle on it, even one that shares it all,
// makes the MoveFileEx of the engine fail): not while a command that saves the book runs, the position moved meanwhile,
// nor when the engine is closed (it saves its book as it ends). The other commands still have the values of the file.
static void test_book_replaced()
{
	for (const char *c : {"book save", "b save", "BOOK Save D:\\x.dat", " book\tsave", "book deviate2 2 4\nbook save", "quit", "Q", "exit", "eof"})
		CHECK(replaces_book_file(c));
	for (const char *c : {"book store", "book deviate2 8 16", "book saved", "echo book save", "book", "", "book load x.dat\nbook deviate 2 4"})
		CHECK(!replaces_book_file(c));
	const int f5 = parse_square("f5"), d6 = parse_square("d6");
	const Position after = Position{}.play(f5);
	const std::wstring path = make_app()->temp_dir_ + L"ng-book-replaced-test.dat", saved = path + L".tmp";
	write_book_file(path, {{after, 0, 18}, {after.play(d6), -3, 21}});
	// the book saved, as the engines save it: written next to the book file, then put in its place
	auto replaced = [&] {
		write_book_file(saved, {{after, 0, 18}, {after.play(d6), -5, 21}});
		return MoveFileExW(saved.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
	};
	auto ready = [&](const wchar_t *args) {
		auto x = make_app();
		x->ini_.set(engine_section(x->kind_), "book", narrow(path));
		start_engine(*x, args);
		x->show_eval_ = x->use_book_ = true;
		x->count_ = false;
		x->game_.play(f5);
		return x;
	};
	auto a = ready(L"--engine");
	auto move_meanwhile = [&] {
		a->game_.go_to(0);
		a->request_analysis();
		a->game_.go_to(1);
		a->request_analysis();
	};
	auto end_learning = [&] {
		feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
		CHECK(!a->learning_ && !a->book_peek_.started());
	};
	// a command that does not save the book: the file is looked up
	a->start_learning("book deviate2 2 4");
	move_meanwhile();
	CHECK(peeked(*a, after) && a->cell_view(d6).value == 3);
	end_learning();
	// book save (the menu, the command box): the file is not opened until the command has ended
	a->start_learning("book save");
	move_meanwhile();
	CHECK(!a->book_peek_.started());
	if (a->book_peek_.running()) peeked(*a, after);  // (open once a position is looked up)
	CHECK(replaced());
	end_learning();
	// a long job had it open: it is closed before the command goes to the engine (here the second of two)
	a->requests_[90] = {Request::BestExport, key_of(Position{})};
	a->best_file_ = L"x";
	a->request_analysis();
	CHECK(peeked(*a, after));
	a->start_learning("book deviate2 2 4\nbook save");
	move_meanwhile();
	CHECK(!a->book_peek_.started());
	CHECK(replaced());
	a->requests_.erase(90);
	end_learning();

	// the engine closed (the window closed) while the file was open: it is closed before the engine is told to quit
	auto b = ready((L"--engine replace \"" + saved + L"\" \"" + path + L"\"").c_str());
	b->requests_[90] = {Request::BestExport, key_of(Position{})};
	b->best_file_ = L"x";
	b->request_analysis();
	CHECK(peeked(*b, after));
	write_book_file(saved, {{after, 0, 18}});
	b->stop_engines();
	CHECK(GetFileAttributesW(saved.c_str()) == INVALID_FILE_ATTRIBUTES);  // (the engine has put it in the place of the book)
	DeleteFileW(saved.c_str());
	DeleteFileW(path.c_str());
}

// the messages of the window of the app, as its loop takes them (the timers too), until `done` or `ms`; false: not done
template <typename F>
static bool pump_until(App &a, F done, DWORD ms)
{
	const ULONGLONG end = GetTickCount64() + ms;
	for (;;) {
		MSG m{};
		while (IsWindow(a.hwnd_) && PeekMessageW(&m, a.hwnd_, 0, 0, PM_REMOVE))
			if (m.message == WM_TIMER || m.message >= WM_APP) a.proc(a.hwnd_, m.message, m.wParam, m.lParam);
		if (done()) return true;
		if (GetTickCount64() >= end) return false;
		Sleep(5);
	}
}

static bool file_there(const std::wstring &f) { return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; }

// the text of `key` up to its first argument ("{0}")
static std::wstring key_head(const char *key)
{
	const std::wstring &t = lang::t(key);
	return t.substr(0, t.find(L'{'));
}

// The main engine saves a changed book as it ends (a large book takes minutes, there is no limit): after a command that
// may change the book, closing it does not wait on the thread of the window, which answers meanwhile (the log says so),
// and the engine is not ended. What was asked is done when it has ended. Otherwise it is ended 2 seconds after "quit",
// as before. An export of the lines of book deviate does not change the book.

// 短い名前（8.3）の無いドライブのふりをする。
struct NoShortNames {
	NoShortNames() { short_names = false; }
	~NoShortNames() { short_names = true; }
};

static void test_save_permissions()
{
	auto a = make_app();
	auto file = path_join(a->temp_dir_, L"protected.txt");
	CHECK(write_file(file, "old"));
	auto descriptor = [&] {
		DWORD bytes = 0;
		GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &bytes);
		std::vector<BYTE> data(bytes);
		CHECK(bytes && GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, data.data(), bytes, &bytes));
		return data;
	};
	auto data = descriptor();
	PACL acl = nullptr;
	BOOL present = FALSE, defaulted = FALSE;
	CHECK(GetSecurityDescriptorDacl(data.data(), &present, &acl, &defaulted) && present && acl);
	if (!acl) return;
	CHECK(SetNamedSecurityInfoW(file.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
	                            nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS);
	SECURITY_DESCRIPTOR_CONTROL control{};
	DWORD revision = 0;
	CHECK(GetSecurityDescriptorControl(descriptor().data(), &control, &revision) && (control & SE_DACL_PROTECTED));
	CHECK(a->replace_path_or_say(file, 0));
	if (a->moves_after_job_.empty()) return;
	CHECK(write_file(a->moves_after_job_.front().from, "new"));
	CHECK(a->finish_moves(0));
	CHECK(GetSecurityDescriptorControl(descriptor().data(), &control, &revision) && (control & SE_DACL_PROTECTED));
	std::string text;
	CHECK(read_file(file, &text) && text == "new");
}

static void test_script_failures()
{
	for (bool save : {false, true}) {
		auto a = make_app();
		a->kind_ = EngineKind::Newedax;
		a->ini_.set("nikque", "exe", "absent.exe");
		if (save) {
			start_engine(*a);
			a->eng_[0].book_changed = true;
		}
		a->script_ = {{1, "engine nikque"}, {1, "log switch_failed"}};
		a->pump_script();
		if (save) {
			CHECK(a->book_saving_ && !a->script_.empty());
			const auto end = GetTickCount64() + 5000;
			while (!a->eng_[0].proc.exited() && GetTickCount64() < end) Sleep(1);
			CHECK(a->eng_[0].proc.exited());
			a->end_save(false);
			pump_app(*a);
		}
		CHECK(!a->eng_[0].alive && a->script_.empty() && !logged(*a, L"switch_failed"));
	}
	{
		auto a = make_app();
		start_engine(*a);
		a->script_ = {{1, "edax book save"}, {1, "log lost_main"}};
		a->pump_script();
		CHECK(a->learning_ && a->moves_after_job_.empty());
		a->eng_[0].proc.close(0);
		a->on_engine(engine_tag(0, 1), 1);
		CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"lost_main"));
	}
	for (bool done : {false, true}) {
		auto a = make_app();
		auto &s = a->eng_[4];
		s.alive = s.proc.start(self, L"--engine", a->temp_dir_, a->hwnd_, WM_ENGINE, engine_tag(4, 1), nullptr);
		s.generation = 1;
		a->show_eval_ = true;
		a->script_ = {{1, "compare on"}, {1, "wait"}, {1, "log compare_finished"}};
		a->pump_script();
		CHECK(a->cmp_busy_ && a->script_waiting() && !logged(*a, L"compare_finished"));
		if (done) {
			s.proc.send("!echo \"M" + std::to_string(a->cmp_marker_id_) + "\"\n!echo \"M" + std::to_string(a->cmp_end_id_) + "\"\n");
			const auto end = GetTickCount64() + 5000;
			while (a->cmp_busy_ && GetTickCount64() < end) {
				MSG m{};
				while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
				Sleep(1);
			}
			pump_app(*a);
			CHECK(!a->cmp_busy_ && logged(*a, L"compare_finished"));
			a->eng_[1].alive = true;
			a->script_ = {{1, "wait"}, {1, "log other_search"}};
			a->pump_script();
			CHECK(a->script_waiting());
		} else {
			a->on_engine(engine_tag(4, 1), 2);
			CHECK(a->compare_ && a->cmp_busy_ && a->script_waiting());
		}
		s.proc.close(0);
		a->on_engine(engine_tag(4, 1), 1);
		CHECK(!a->compare_ && a->script_.empty() == !done);
	}
}

// G21: つながらない共有の結果を 60 秒だけ覚え、その間も共有への書き込みは断り、ふつうの場所への書き込みは許す。
static void test_unreachable_share_cache()
{
	struct CacheReset {
		~CacheReset() {
			set_unreachable_share_clock({});
			reset_unreachable_share_cache();
		}
	} guard;
	auto now = std::chrono::steady_clock::now();
	set_unreachable_share_clock([&] { return now; });
	reset_unreachable_share_cache();

	auto a = make_app();
	a->write_guard_.enable();
	const auto root = path_join(a->temp_dir_, L"g21-share");
	const auto out = path_join(root, L"ordinary.txt"), own = path_join(root, L"own.dat");
	CHECK(make_dir(root) && write_file(own, "book"));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "dir", narrow(root));
	const std::wstring lost = L"\\\\localhost\\nikque-gui-no-such-share\\book.dat";
	a->kind_ = EngineKind::Nikque18;
	a->ini_.set("nikque", "book", narrow(own));
	a->ini_.set("newedax", "book", narrow(lost));

	CHECK(unreachable_share_probe_count() == 0);
	CHECK(a->book_conflict(out, true).empty());
	CHECK(unreachable_share_probe_count() == 1);

	// 59 秒の間、他エンジンの book 確認側は再照合せず、ふつうの場所への書き込みを許す。
	now += std::chrono::seconds(59);
	CHECK(a->book_conflict(out, true).empty() && WriteGuard::allows(out) && write_file(out, "ok"));
	CHECK(unreachable_share_probe_count() == 1);
	// F: 保存先の側は覚えだけで断らず 1 度は確かめ、届かない時は err.book_path_unknown の文言で断る。
	size_t expected_probes = 1;
	for (const std::wstring &target : {
	         lost,
	         std::wstring(L"\\\\localhost\\nikque-gui-no-such-share\\other.dat"),
	         std::wstring(L"//LOCALHOST/NIKQUE-GUI-NO-SUCH-SHARE/other.dat"),
	         std::wstring(L"\\\\?\\UNC\\localhost\\nikque-gui-no-such-share\\book.dat"),
	     }) {
		const std::wstring why0 = a->book_conflict(target, false);
		++expected_probes;
		CHECK(!why0.empty() && why0 == lang::f("err.book_path_unknown", {target}) &&
		      why0 != lang::f("err.other_book", {a->engine_name(), target}));
		const std::wstring why1 = a->book_conflict(target, true);
		++expected_probes;
		CHECK(!why1.empty() && why1 == lang::f("err.book_path_unknown", {target}));
	}
	CHECK(unreachable_share_probe_count() == expected_probes);
	// 共有以外の解けない道（ドライブ相対など）も err.book_path_unknown で断り、実際の book 衝突は err.other_book になる。
	CHECK(a->book_conflict(L"C:bad.dat", true) == lang::f("err.book_path_unknown", {L"C:bad.dat"}));
	CHECK(a->book_conflict(own, true) == lang::f("err.other_book", {a->engine_name(), own}));

	// 自分の book がつながらない共有にあっても、ふつうの場所への書き込みはキャッシュを使って再照合しない。
	a->ini_.set("nikque", "book", narrow(lost));
	a->ini_.set("newedax", "book", narrow(own));
	CHECK(a->book_conflict(out, true).empty());
	CHECK(unreachable_share_probe_count() == expected_probes);
	CHECK(a->book_conflict(lost, false) == lang::f("err.book_path_unknown", {lost}));
	++expected_probes;
	CHECK(a->book_conflict(L"\\\\localhost\\nikque-gui-no-such-share\\sub\\x.dat", false) ==
	      lang::f("err.book_path_unknown", {L"\\\\localhost\\nikque-gui-no-such-share\\sub\\x.dat"}));
	++expected_probes;
	CHECK(a->engine_aux_conflict(lost, false));
	++expected_probes;
	CHECK(unreachable_share_probe_count() == expected_probes);
	// 4 言語すべてで err.book_path_unknown が別の文言になること。
	for (const char *code : {"ja", "en", "zh-Hans", "zh-Hant"}) {
		lang::load(src_dir, code);
		const auto unk = lang::f("err.book_path_unknown", {lost});
		const auto oth = lang::f("err.other_book", {a->engine_name(), lost});
		CHECK(!unk.empty() && unk != L"err.book_path_unknown" && unk != oth);
	}
	lang::load(src_dir, "ja");

	// 60 秒経過後は他エンジンの book 確認側も再照合する。
	now += std::chrono::seconds(60);
	CHECK(a->book_conflict(out, true).empty());
	CHECK(unreachable_share_probe_count() == expected_probes + 1);
	CHECK(a->book_conflict(out, true).empty());
	CHECK(unreachable_share_probe_count() == expected_probes + 1);

	// G19: option-file 1 段・欠落・読めない・文字コード変換不能ログ先の直接確認（ハードリンク不要）。
	a->kind_ = EngineKind::Newedax;
	a->ini_.set("nikque", "book", narrow(own));
	a->ini_.set("newedax", "book", narrow(path_join(root, L"other.dat")));
	a->ini_.set("newedax", "exe", narrow(self));
	a->ini_.set("newedax", "eval", narrow(self));
	const auto cfg = path_join(root, L"edax.ini"), sub = path_join(root, L"sub.ini"), deep = path_join(root, L"deep.ini");
	CHECK(write_file(sub, "ui-log-file = own.dat\n") && write_file(cfg, "option-file = sub.ini\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(sub, "ui-log-file = ok.log\n") && a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "ui-log-file = own.dat\n") && write_file(sub, "option-file = deep.ini\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "ui-log-file = ok.log\n") && a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "o = .\\SUB.ini\n") && !a->engine_files_ok(EngineKind::Newedax));
	for (const auto &file : {deep, cfg}) {
		a->log_.clear();
		CHECK(write_file(file, "o = nonexistent.ini\n"));
		CHECK(a->engine_files_ok(EngineKind::Newedax));
		CHECK(logged(*a, lang::f("log.engine_option_file_skip", {path_join(root, L"nonexistent.ini")})));
	}
	a->log_.clear();
	CHECK(write_file(cfg, "ui-log-file = \x81\x7f.log\n"));
	CHECK(a->engine_files_ok(EngineKind::Newedax) == decode_text("\x81\x7f.log", engine_code_page()).has_value());
	DeleteFileW(deep.c_str());
	DeleteFileW(sub.c_str());
	DeleteFileW(cfg.c_str());
}

// 守りが断りすぎない事：book の置き場が使えない時や、日本語と空白の道でも、ほかの保存は働く。
static void test_book_guard_not_too_strict()
{
	auto a = make_app();
	a->write_guard_.enable();  // 試しの窓は prepare を通らないので、ここで守りを有効にする。
	const auto root = path_join(a->temp_dir_, L"守り 試し");
	const auto books = path_join(root, L"本 置き場"), out = path_join(root, L"出力 先");
	CHECK(make_dir(root) && make_dir(books) && make_dir(out));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "dir", narrow(root));
	const auto check_writes = [&](const wchar_t *what) {
		const auto file = path_join(out, L"棋譜 一覧.txt");
		a->ini_path_ = path_join(out, L"config.ini");
		const bool ok = a->book_conflict(file, true).empty() && WriteGuard::allows(file) && write_file(file, "x") &&
		                a->save_config() && a->save_log(path_join(out, L"log.txt")) &&
		                WriteGuard::allows(path_join(a->temp_dir_, L"f1.txt"));
		if (!ok) std::printf("refused: %s\n", narrow(what).c_str());
		CHECK(ok);
	};
	std::wstring away;
	for (wchar_t c = L'D'; c <= L'Z' && away.empty(); ++c)
		if (!(GetLogicalDrives() & (1u << (c - L'A')))) away = std::wstring(1, c) + L":\\books\\away.dat";
	const auto set_books = [&](const std::wstring &own, const std::wstring &other) {
		a->ini_.set("nikque", "book", narrow(own));
		a->ini_.set("newedax", "book", narrow(other));
	};
	const auto own = path_join(books, L"自分 の.dat");
	CHECK(write_file(own, "book"));
	a->kind_ = EngineKind::Nikque18;
	set_books(path_join(books, L"無い.dat"), path_join(books, L"これも無い.dat"));
	check_writes(L"no book");
	set_books(own, own);
	check_writes(L"same book");
	if (!away.empty()) {
		set_books(own, away);
		check_writes(L"other drive away");
		set_books(away, own);
		check_writes(L"own drive away");
		CHECK(!a->book_conflict(away, true).empty() && !WriteGuard::allows(own));
	}
	set_books(L"\\\\nikque-no-such-host\\share\\book.dat", own);
	check_writes(L"unreachable share");
	// 切れた共有や、先の無いジャンクションの下に相手の book があっても断らない。
	const auto gone = path_join(root, L"gone-target"), dangling = path_join(root, L"gone-link");
	CHECK(CreateDirectoryW(gone.c_str(), nullptr) &&
	      _wsystem((L"mklink /J \"" + dangling + L"\" \"" + gone + L"\" >nul").c_str()) == 0 && RemoveDirectoryW(gone.c_str()));
	{
		const std::wstring lost = L"\\\\localhost\\nikque-gui-no-such-share\\book.dat";
		set_books(own, lost);
		check_writes(lost.c_str());
		CHECK(!a->book_conflict(lost, true).empty() && !a->book_conflict(own, true).empty() && !WriteGuard::allows(own));
	}
	{
		const std::wstring broken = path_join(dangling, L"book.dat");
		set_books(own, broken);
		check_writes(broken.c_str());
		CHECK(!a->book_conflict(broken, true).empty() && !a->book_conflict(own, true).empty() && !WriteGuard::allows(own));
	}
	CHECK(RemoveDirectoryW(dangling.c_str()));
	set_books(own, path_join(books, L"別.dat"));
	const std::wstring deny = L"icacls \"" + books + L"\" /deny *S-1-1-0:(WD,AD) >NUL";
	CHECK(_wsystem(deny.c_str()) == 0);
	CHECK(!write_file(path_join(books, L"new.txt"), "x"));
	check_writes(L"read-only book folder");
	CHECK(!WriteGuard::allows(own));
	CHECK(_wsystem((L"icacls \"" + books + L"\" /remove:d *S-1-1-0 >NUL").c_str()) == 0);
}

static void test_book_and_compare()
{
	auto a = make_app();
	std::wstring err;
	const auto nikque = path_join(a->temp_dir_, L"nikque-test"), heath = path_join(a->temp_dir_, L"heath-test");
	CHECK(make_dir(nikque) && make_dir(path_join(nikque, L"data")) && make_dir(heath));
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	a->ini_.set("nikque", "dir", narrow(nikque));
	a->ini_.set("newedax", "dir", narrow(heath));
	a->search_engine_ = false;
	// 以前の履歴、手動選択、別名保存、設定からの起動で同じ実体を守る。
	const auto original = path_join(nikque, L"data\\book.dat"), alias = path_join(heath, L"alias.dat");
	CHECK(write_file(original, "test") && CreateHardLinkW(alias.c_str(), original.c_str(), nullptr));
	a->write_guard_.enable();  // 試しの窓は prepare を通らないので、ここで守りを有効にする。
	a->ini_.set("books", "recent1", narrow(original));
	// 実物に触れず、各操作の後に 4 バイトとリンクの両方を確認する。
	std::error_code ec;
	const auto intact = [&] {
		std::string bytes;
		CHECK(read_file(original, &bytes) && bytes == "test" && std::filesystem::equivalent(original, alias, ec));
	};
	for (const char *line : {"s alias.dat", "save alias.dat", "set save =alias.dat", "book bestlines id=2 file=alias.dat",
	                         "B BESTLINES FILE=\"alias.dat\"", "book bestlines fi\"le\"=alias.dat", "set b =export alias.dat",
	                         "book extract draw alias.dat", "base correct alias.dat 2", "base complete alias.dat",
	                         "base append in alias.dat", "base unique in alias.dat", "base problem in 2 alias.dat",
	                         "base tofen in 2alias.dat", "edaxify alias.dat", "select-hard in alias.dat", "script-to-obf in alias.dat",
	                         "book-file alias.dat", "set -book-file = alias.dat", "option-file settings.ini", "ui-log-file alias.dat",
	                         "book deviate export alias.dat", "b deviate3 1 2export alias.dat",
	                         "book bestlines file=ok file=ALIAS.DAT", "save .\\alias.dat", "set book =save alias.dat",
	                         "book info\nbook bestlines id=1 file=alias.dat", "book bestlines file=alias.dat:stream"}) {
		CHECK(a->queued_book_conflict(line));
	}
	CHECK(!a->queued_book_conflict("book bestlines id=1 file=ordinary.txt"));
	CHECK(!a->queued_book_conflict("book merge alias.dat"));
	FileLock lock;
	CHECK(!lock.lock(alias, true));
	lock.close();
	// 一時フォルダーの掃除は、中にある book の別名を消さない。
	const auto saved_temp = a->temp_dir_;
	a->temp_dir_ = path_join(heath, L"cleanup");
	const auto leftover = path_join(a->temp_dir_, L"out");
	CHECK(make_dir(a->temp_dir_) && CreateHardLinkW(leftover.c_str(), original.c_str(), nullptr));
	CHECK(make_dir(path_join(a->temp_dir_, L".nikque-gui-temp-v1")));
	CHECK(a->temp_lock_.lock(path_join(a->temp_dir_, L".lock"), true));
	a->cleanup_temp_dir();
	CHECK(file_exists(leftover));
	a->temp_dir_ = saved_temp;
	CHECK(DeleteFileW(leftover.c_str()));
	intact();
	const auto spaced = path_join(heath, L"long name for book.txt");
	CHECK(CreateHardLinkW(spaced.c_str(), original.c_str(), nullptr));
	CHECK(a->queued_book_conflict("save long name for book.txt"));
	CHECK(a->queued_book_conflict("book bestlines id=2 file=\"long name for book.txt\""));
	wchar_t short_path[MAX_PATH];
	const DWORD length = GetShortPathNameW(spaced.c_str(), short_path, MAX_PATH);
	if (length && length < MAX_PATH && !same_file(short_path, spaced)) {
		CHECK(!a->save_log(short_path));
		CHECK(a->queued_book_conflict("save " + narrow(short_path)));
		std::puts("8.3 OK");
	}
	for (const auto &[name, command] : std::vector<std::pair<std::wstring, std::string>>{
	         {L"weval.ppm", "weval games.wtb"}, {L"WTHOR.JOU", "base append in games.wtb"},
	         {L"out.txt.saving.123", "book bestlines id=1 file=out.txt"},
	         {L"games.txt.completing.txt", "base complete games.txt"}}) {
		const auto other_file = path_join(heath, name);
		CHECK(CreateHardLinkW(other_file.c_str(), original.c_str(), nullptr));
		CHECK(a->queued_book_conflict(command));
		CHECK(DeleteFileW(other_file.c_str()));
		intact();
	}
	const auto config = path_join(heath, L"edax.ini");
	CHECK(write_file(config, "set UI_LOG_FILE = alias.dat\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(config, "ui-log-file = ordinary.log\n") && a->engine_files_ok(EngineKind::Newedax));
	// 別名の book も入れ子の深さによらず守る。
	const auto sub_opt = path_join(heath, L"sub.ini");
	const auto deep_opt = path_join(heath, L"deep.ini");
	CHECK(write_file(sub_opt, "ui-log-file = alias.dat\n"));
	CHECK(write_file(config, "option-file = sub.ini\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(sub_opt, "ui-log-file = ordinary.log\n"));
	CHECK(a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep_opt, "ui-log-file = alias.dat\n"));
	CHECK(write_file(sub_opt, "option-file = deep.ini\n"));
	a->log_.clear();
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(config, "o = missing-opt.ini\n"));
	a->log_.clear();
	CHECK(a->engine_files_ok(EngineKind::Newedax));
	CHECK(logged(*a, lang::f("log.engine_option_file_skip", {path_join(heath, L"missing-opt.ini")})));
	CHECK(write_file(sub_opt, std::string_view("a\0b", 3)));
	CHECK(write_file(config, "option-file = sub.ini\n"));
	a->log_.clear();
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(config, "ui-log-file = \x81\x7f.log\n"));
	a->log_.clear();
	CHECK(a->engine_files_ok(EngineKind::Newedax) == decode_text("\x81\x7f.log", engine_code_page()).has_value());
	CHECK(DeleteFileW(deep_opt.c_str()));
	CHECK(DeleteFileW(sub_opt.c_str()));
	CHECK(DeleteFileW(config.c_str()));
	// GUI 自身の書き込みの道。
	CHECK(!a->script_command("screenshot " + narrow(original), 1, &err));
	for (const auto &line : {"savelog " + narrow(alias), "list save " + narrow(original)}) {
		CHECK(!a->script_command(line, 1, &err));
		intact();
	}
	CHECK(!a->script_command("learn book bestlines file=alias.dat", 1, &err));
	a->learn_queue_.clear();
	CHECK(!a->write_missing(alias));
	const auto extended = L"\\\\?\\" + std::filesystem::path(original).lexically_normal().wstring();
	CHECK(std::filesystem::equivalent(extended, original, ec) && !a->save_log(extended));
	CHECK(!copy_file(config, alias) && !copy_file(self, alias));
	const auto removable = path_join(heath, L"for-delete");
	CHECK(CreateHardLinkW(removable.c_str(), original.c_str(), nullptr));
	CHECK(!delete_file(removable) && std::filesystem::equivalent(removable, original, ec));
	CHECK(DeleteFileW(removable.c_str()));
	CHECK(!move_file(alias, alias + L".moved"));
	intact();
	int warned = 0;
	a->message_hook_ = [&](const std::wstring &s, UINT) {
		if (s.find(lang::t("engine.nikque")) != std::wstring::npos) ++warned;
		return IDCANCEL;
	};
	a->ini_.set("newedax", "recent1", "alias.dat");
	a->on_command(cmd::RecentBook0);
	CHECK(warned == 1 && a->ini_.get("newedax", "book").empty());
	a->ini_.set("newedax", "recent1", narrow(original));
	warned = 0;
	a->on_command(cmd::RecentBook0);
	a->pick_open_hook_ = [&](const std::wstring &) { return alias; };
	a->on_command(cmd::OpenBook);
	CHECK(warned == 2 && a->ini_.get("newedax", "book").empty());
	a->pick_save_hook_ = a->pick_open_hook_;
	App::JobFiles files;
	std::wstring warning;
	std::string command;
	CHECK(!a->book_job(cmd::BookSaveAs, &command, &warning, &files));
	for (int id : {cmd::LearnExport, cmd::LearnExtract}) {
		App::JobFiles outputs;
		CHECK(!a->book_job(id, &command, &warning, &outputs));
	}
	for (const char *line : {"book info\nb save alias.dat", "book export alias.dat", "b extract ALL alias.dat", "book extract draw alias.dat"})
		CHECK(a->queued_book_conflict(line));
	{
		App::JobFiles batch;
		CHECK(!a->prepare_book_commands("book info\nb save alias.dat", &command, &batch));
		CHECK(a->prepare_book_commands("book info\nb export safe.txt\nbook extract draw lines.txt", &command, &batch));
		CHECK(batch.moves.size() == 2 && batch.moves[0].book_text && !batch.moves[1].book_text);
		CHECK(command.starts_with("book info\nb export ") && command.find("safe.txt") == std::string::npos);
	}
	a->ini_.set("nikque", "book", "other.dat");
	a->ini_.set("newedax", "dir", narrow(nikque));
	CHECK(a->book_conflict(a->book_file()).empty());
	a->ini_.set("nikque", "book", "");
	CHECK(!a->book_conflict(a->book_file()).empty());
	a->ini_.set("newedax", "dir", narrow(heath));
	const auto copy = path_join(heath, L"copy.dat");
	CHECK(CopyFileW(original.c_str(), copy.c_str(), TRUE));
	a->message_hook_ = [](const std::wstring &, UINT) { return IDOK; };
	a->pick_open_hook_ = [&](const std::wstring &) { return copy; };
	a->on_command(cmd::RecentBook0);
	CHECK(a->eng_[0].alive && a->book_file() == copy);
	CHECK(a->ini_.get("newedax", "recent1") == narrow(copy) && a->ini_.get("books", "recent1") == narrow(original));
	CHECK(!a->script_command("tool book save alias.dat", 1, &err));
	CHECK(!a->script_command("edax save alias.dat", 1, &err) && !a->learning_);
	for (const char *prefix : {"tool ", "edax ", "learn "}) {
		CHECK(!a->script_command(std::string(prefix) + "book bestlines id=1 file=\"alias.dat\"", 1, &err));
		a->learn_queue_.clear();
		intact();
	}
	{
		const NoShortNames no_short;
		CHECK(!a->script_command("edax save \"" + narrow(spaced) + "\"", 1, &err));
		CHECK(!a->learning_ && a->reads_after_job_.empty());
		intact();
	}
	CHECK(!a->script_command("edax book save alias.dat", 1, &err));
	CHECK(!a->script_command("edax b save \"" + narrow(alias) + "\"", 1, &err));
	CHECK(!a->script_command("learn book save alias.dat", 1, &err));
	CHECK(!a->learning_ && a->learn_queue_.empty());
	CHECK(!a->script_command("learn b extract draw alias.dat", 1, &err));
	a->learn_queue_.clear();
	CHECK(a->script_command("learn book export result.txt", 1, &err));
	CHECK(a->script_command("learn start", 1, &err));
	CHECK(a->moves_after_job_.size() == 1 && a->moves_after_job_.front().book_text);
	a->learning_ended();
	CHECK(!a->script_command("edax b export alias.dat", 1, &err));
	if (a->learning_) a->learning_ended();
	CHECK(!a->script_command("tool book extract all alias.dat", 1, &err));
	if (a->tool_busy_) a->stop_tool();
	CHECK(a->script_command("learn book save later.dat", 1, &err));
	CHECK(CreateHardLinkW(path_join(heath, L"later.dat").c_str(), original.c_str(), nullptr));
	CHECK(!a->script_command("learn start", 1, &err) && !a->learning_ && !a->queue_running_);
	a->learn_queue_.clear();
	a->eng_[0].book_changed = false;  // 試験用プロセスは book を変更しない。
	a->stop_engines([] {});
	a->ini_.set("newedax", "book", narrow(alias));
	a->start_engines();
	CHECK(!a->eng_[0].alive && !a->eng_[0].error.empty());
	a->stop_engines([] {});
	a->message_hook_ = [](const std::wstring &, UINT) { return IDOK; };
	a->show_eval_ = true;
	CHECK(a->script_command("compare on", 1, &err) && a->cmp_busy_);
	auto &partial = a->cache_.get(a->game_.now());
	partial.moves.front().cmp_searched = partial.moves.front().searched = true;
	a->script_ = {{1, "wait"}, {1, "log after_failure"}};
	a->pump_script();
	CHECK(a->script_waiting() && !logged(*a, L"after_failure"));
	a->eng_[4].proc.close(0);
	a->on_engine(engine_tag(4, a->eng_[4].generation), 1);
	CHECK(!a->compare_ && !partial.moves.front().cmp_searched && partial.moves.front().searched);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_failure"));
	CHECK(a->script_command("compare on", 1, &err) && a->eng_[4].alive);
	a->set_compare(false);
	a->ini_.set("nikque", "exe", "absent.exe");
	CHECK(!a->script_command("compare on", 1, &err) && !err.empty() && !a->compare_);
}

static void test_close_waits_for_save()
{
	const std::wstring saved = make_app()->temp_dir_ + L"ng-close-saved.txt";
	// the engine has saved its book (a command that changes it, ended), 2.6 seconds after "quit"
	auto saving_app = [&](const std::wstring &book = {}) {
		DeleteFileW(saved.c_str());
		auto a = make_app();
		if (!book.empty())
			for (const char *sec : {"nikque", "newedax"}) {  // (the engine started again: this program, which ends at once)
				a->ini_.set(sec, "dir", narrow(a->temp_dir_));
				a->ini_.set(sec, "exe", narrow(self));
				a->ini_.set(sec, "eval", narrow(self));
				if (std::string_view(sec) == engine_section(a->kind_)) a->ini_.set(sec, "book", narrow(book));
			}
		a->search_engine_ = false;
		start_engine(*a, (L"--engine slowquit 2600 \"" + saved + L"\"").c_str());
		a->start_learning("book store");
		feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
		CHECK(!a->learning_);
		return a;
	};
	auto quick = [](ULONGLONG t0) { return GetTickCount64() - t0 < 1000; };
	std::vector<std::wstring> asked;
	int answer = IDNO;
	auto hook = [&](App &a) {
		asked.clear();
		a.message_hook_ = [&](const std::wstring &text, UINT) {
			asked.push_back(text);
			return answer;
		};
	};
	auto asked_for = [&](const char *key) {
		const std::wstring head = key_head(key);
		return std::any_of(asked.begin(), asked.end(), [&](const std::wstring &s) { return s.starts_with(head); });
	};

	// no command that changes the book, or an export: ended 2 seconds after "quit" (the file is not made)
	for (const int k : {0, 2}) {
		DeleteFileW(saved.c_str());
		auto a = make_app();
		start_engine(*a, (L"--engine slowquit 2600 \"" + saved + L"\"").c_str());
		if (k == 2) {
			a->eng_[0].exports = true;
			CHECK(a->start_deviate_export("deviate", 2, 4, "leaf", a->temp_dir_ + L"\\ng-export.txt"));
			feed(*a, "!echo: \"M" + std::to_string(a->learn_end_id_) + "\" is not on or off; ignored\n");
			CHECK(!a->learning_);
		}
		a->stop_engines();
		CHECK(!a->eng_[0].proc.running() && !file_there(saved) && !logged(*a, lang::t("log.engine_saving")));
	}

	// the window closed: the call returns at once, the window is there and answers until the book is saved, then closes
	{
		auto a = saving_app();
		hook(*a);
		const HWND w = a->hwnd_;
		const ULONGLONG t0 = GetTickCount64();
		a->proc(w, WM_CLOSE, 0, 0);
		CHECK(quick(t0) && IsWindow(w) && !file_there(saved) && logged(*a, lang::t("log.engine_saving")));
		CHECK(pump_until(*a, [&] { return !IsWindow(w); }, 10000));
		CHECK(file_there(saved) && logged(*a, key_head("log.engine_saved")) && asked.empty());
	}
	// closed again meanwhile: asked whether to cut the save; no: it goes on (the book is saved), then the window closes
	{
		auto a = saving_app();
		hook(*a);
		const HWND w = a->hwnd_;
		a->proc(w, WM_CLOSE, 0, 0);
		answer = IDNO;
		const ULONGLONG t0 = GetTickCount64();
		a->proc(w, WM_CLOSE, 0, 0);
		CHECK(quick(t0) && asked_for("ask.cut_save") && IsWindow(w));
		CHECK(pump_until(*a, [&] { return !IsWindow(w); }, 10000) && file_there(saved));
	}
	// yes: the engine is ended now, and the window closes (the book is not saved)
	{
		auto a = saving_app();
		hook(*a);
		const HWND w = a->hwnd_;
		a->proc(w, WM_CLOSE, 0, 0);
		answer = IDYES;
		a->proc(w, WM_CLOSE, 0, 0);
		CHECK(asked_for("ask.cut_save"));
		CHECK(pump_until(*a, [&] { return !IsWindow(w); }, 2000) && !a->eng_[0].proc.running());
		CHECK(!file_there(saved) && logged(*a, key_head("log.engine_save_cut")));
	}
	// closed by "quit" of a script: not asked, the window closes after the save
	{
		auto a = saving_app();
		hook(*a);
		const HWND w = a->hwnd_;
		a->script_quit_ = true;
		a->proc(w, WM_CLOSE, 0, 0);
		answer = IDYES;
		a->proc(w, WM_CLOSE, 0, 0);
		CHECK(asked.empty());
		CHECK(pump_until(*a, [&] { return !IsWindow(w); }, 10000) && file_there(saved));
	}
	// the last lines of the engine (its save said, or why not) reach the log, also when its end is found before the
	// window has taken them (here the timer before the message of the lines)
	{
		DeleteFileW(saved.c_str());
		auto a = make_app();
		start_engine(*a, (L"--engine slowquit 0 \"" + saved + L"\"").c_str());
		a->eng_[0].book_changed = true;  // (a command that changes the book was sent)
		a->stop_engines();
		for (const ULONGLONG end = GetTickCount64() + 5000; !a->eng_[0].proc.exited() && GetTickCount64() < end;) Sleep(1);
		a->proc(a->hwnd_, WM_TIMER, kTimerSave, 0);
		CHECK(!a->eng_[0].proc.running() && file_there(saved) && logged(*a, L"Saving book to"));
		CHECK(logged(*a, key_head("log.engine_saved")));
	}
	// what was started while the book was saved (the window answers: here the search engine and a job of the list) is
	// stopped before the window goes
	{
		auto a = saving_app();
		hook(*a);
		const HWND w = a->hwnd_;
		a->proc(w, WM_CLOSE, 0, 0);
		start_search_engine(*a);
		a->run_task(L"ng-wait", [](ng::stop_token st) {
			while (!st.stop_requested()) Sleep(5);
			return std::function<void()>{};
		});
		CHECK(a->eng_[1].proc.running() && a->task_.joinable());
		CHECK(pump_until(*a, [&] { return !IsWindow(w); }, 10000) && file_there(saved));
		CHECK(!a->eng_[1].proc.running() && !a->task_.joinable());
	}
	// the book read again: the main engine starts again after the save (once); meanwhile what would close or start the
	// engines, or use the main engine, is refused (said), and a script waits
	{
		const std::wstring book = make_app()->temp_dir_ + L"ng-close-book.dat";
		auto a = saving_app(book);
		hook(*a);
		const ULONGLONG t0 = GetTickCount64();
		a->restart_main_engine();
		CHECK(quick(t0) && !file_there(saved) && a->eng_[0].generation == 1);
		a->on_command(cmd::RestartEngines);
		a->on_command(cmd::ReloadBook);
		a->on_command(cmd::BookShowInfo);
		a->switch_book(book + L"2");
		a->restart_engines();
		a->restart_main_engine();
		CHECK(asked.size() == 6 && std::all_of(asked.begin(), asked.end(), [](const std::wstring &s) { return s == lang::t("save.busy"); }));
		CHECK(a->ini_.get(engine_section(a->kind_), "book") == narrow(book));
		a->script_.push_back({1, "log ng-after-save"});
		a->pump_script();
		CHECK(!logged(*a, L"ng-after-save"));
		CHECK(pump_until(*a, [&] { return a->eng_[0].generation != 1; }, 10000));
		CHECK(file_there(saved) && a->eng_[0].generation == 2 && logged(*a, key_head("log.engine_saved")));
		CHECK(pump_until(*a, [&] { return logged(*a, L"ng-after-save"); }, 2000));
		a->stop_engines();
	}
	// the engines started meanwhile (the search engine after it hung): the book file is not opened, which the engine may
	// be replacing (here a book form 2 of newedax, which nikque.18 cannot read, would be said)
	{
		const std::wstring book = make_app()->temp_dir_ + L"ng-close-form2.dat";
		if (FILE *f = _wfsopen(book.c_str(), L"wb", _SH_DENYNO)) {
			std::fputs("NEDXBOOK", f);
			std::fclose(f);
		}
		auto a = saving_app(book);
		hook(*a);
		a->stop_engines();
		a->start_engines();
		CHECK(asked.empty() && a->eng_[0].generation == 1);
		CHECK(pump_until(*a, [&] { return !a->eng_[0].proc.running(); }, 10000) && file_there(saved));
		DeleteFileW(book.c_str());
	}
	{
		auto a = saving_app();
		hook(*a);
		auto &old = a->cache_.get(a->game_.now());
		old.cmp_done = old.moves.front().cmp_searched = old.moves.front().searched = true;
		std::wstring err;
		CHECK(a->script_command("engine nikque", 1, &err));
		CHECK(a->book_saving_ && !old.cmp_done && !old.moves.front().cmp_searched && !old.moves.front().searched);
		CHECK(pump_until(*a, [&] { return !a->book_saving_; }, 10000));
	}
	// a learning in progress reads "quit" only after its end: ended after 2 seconds, without asking (as before)
	{
		DeleteFileW(saved.c_str());
		auto a = make_app();
		hook(*a);
		start_engine(*a, (L"--engine slowquit 2600 \"" + saved + L"\"").c_str());
		a->start_learning("book store");
		const HWND w = a->hwnd_;
		a->proc(w, WM_CLOSE, 0, 0);
		CHECK(!IsWindow(w) && asked.empty() && !a->eng_[0].proc.running() && !file_there(saved));
	}
	DeleteFileW(saved.c_str());
}

// The save of the book as the main engine ends fails (its ERROR line with a last line not ended, an end that is not
// normal, or "@save ok=0"): the log and a box say it was not saved (not "saved"), the queue of learning jobs does not go
// on, and what was asked after the save is done. A save said, or ended as usual, is saved.
static void test_save_failed()
{
	const std::wstring saved = make_app()->temp_dir_ + L"ng-save-failed.txt";
	for (const std::string how : {"error", "crash", "said", "saidok", ""}) {
		DeleteFileW(saved.c_str());
		auto a = make_app();
		std::vector<std::wstring> asked;
		a->message_hook_ = [&](const std::wstring &text, UINT) {
			asked.push_back(text);
			return IDOK;
		};
		start_engine(*a, (L"--engine slowquit 0 \"" + saved + L"\" " + widen(how)).c_str());
		a->eng_[0].book_changed = true;  // (a command that changes the book was sent)
		a->learn_queue_.push_back({Position{}, "", "book store"});
		a->queue_running_ = true;
		bool then = false;
		a->stop_engines([&] { then = true; });
		CHECK(a->book_saving_);
		for (const ULONGLONG end = GetTickCount64() + 5000; !a->eng_[0].proc.exited() && GetTickCount64() < end;) Sleep(1);
		a->proc(a->hwnd_, WM_TIMER, kTimerSave, 0);
		const bool ok = how == "saidok" || how.empty();
		CHECK(then && !a->book_saving_ && a->book_save_failed_ == !ok);
		CHECK(logged(*a, key_head("log.engine_saved")) == ok && logged(*a, key_head("log.engine_save_failed")) == !ok);
		CHECK(a->queue_running_ == ok && asked.size() == (ok ? 0u : 1u));
		if (how == "error") {  // (the last line, not ended: once)
			int n = 0;
			for (const auto &l : a->log_) n += l.find(L"existing book was not replaced") != std::wstring::npos;
			CHECK(n == 1);
		}
	}
	DeleteFileW(saved.c_str());
}

// Going on with the last learning from its file saved on the way: only on the book it learned, and from a file saved
// after it started (else the file is of another learning); else it is said and nothing is sent. Gone on with, it keeps
// its start.
static void test_continue_learning()
{
	namespace fs = std::filesystem;
	auto a = make_app();
	const std::wstring book = a->temp_dir_ + L"ng-cont-book.dat", other = a->temp_dir_ + L"ng-cont-other.dat";
	const std::wstring dev = book + L".dev";
	for (const std::wstring &f : {book, dev})
		if (FILE *fp = _wfsopen(f.c_str(), L"wb", _SH_DENYNO)) std::fclose(fp);
	fs::last_write_time(dev, fs::last_write_time(book) + std::chrono::seconds(60));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "book", narrow(book));
	std::vector<std::wstring> asked;
	a->message_hook_ = [&](const std::wstring &text, UINT) {
		asked.push_back(text);
		return IDOK;
	};
	auto asked_for = [&](const char *key) {
		const std::wstring head = key_head(key);
		return std::any_of(asked.begin(), asked.end(), [&](const std::wstring &s) { return s.starts_with(head); });
	};
	const long long now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	start_engine(*a, L"--engine load ok");
	a->ini_.set("learn", "last_command", "book deviate 2 4");
	a->ini_.set("learn", "last_start", Position{}.to_board_string());
	a->ini_.set("learn", "last_moves", "");
	// the last learning was on another book (or its book is not known)
	for (const std::string last : {narrow(other), std::string()}) {
		asked.clear();
		a->ini_.set("learn", "last_book", last);
		a->ini_.set("learn", "last_started", std::to_string(now - 3600));
		a->continue_learning();
		CHECK(asked_for("learn.other_book") && !asked_for("learn.ask_continue") && !a->learning_);
	}
	// this book, but the file saved on the way is older than its start
	asked.clear();
	a->ini_.set("learn", "last_book", narrow(book));
	a->ini_.set("learn", "last_started", std::to_string(now + 3600));
	a->continue_learning();
	CHECK(asked_for("learn.old_saved") && !a->learning_);
	// both: it goes on, and its start stays
	asked.clear();
	a->ini_.set("learn", "last_started", std::to_string(now - 3600));
	// the file is loaded first ("book load", then a marker): the learning goes on when it is said loaded
	auto wait_load = [&] {
		for (const ULONGLONG end = GetTickCount64() + 10000; a->load_wait_.end_id && GetTickCount64() < end; Sleep(1)) {
			// (no further than the answer: the engine of the test ends the learning at once)
			for (MSG m{}; a->load_wait_.end_id && PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);) a->on_engine(m.wParam, m.lParam);
		}
		CHECK(a->load_wait_.end_id == 0);
		play_timer(*a, kTimerLoadBox);  // (the box comes after the lines of the engine are read)
	};
	asked.clear();
	a->ini_.set("learn", "last_started", std::to_string(now - 3600));
	a->continue_learning();
	CHECK(asked_for("learn.ask_continue") && !a->learning_ && a->load_wait_.end_id != 0 && a->book_held());
	wait_load();
	CHECK(a->learning_ && !asked_for("learn.load_failed"));
	CHECK(a->ini_.get("learn", "last_started") == std::to_string(now - 3600) && a->ini_.get("learn", "last_book") == narrow(book));
	// not loaded ("@load ok=0", an ERROR line from an engine that does not say "@load", the engine ended): the learning
	// does not go on, the log and a box say it; an engine that says nothing and no error: it goes on (as before "@load")
	for (const std::string how : {"fail", "error", "warning", "end", "none"}) {
		a->eng_[0].proc.close(0);
		MSG m{};  // (the end of the engine closed, of the same tag as the next one: not taken)
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) {}
		a->learning_ = false;
		a->forget_main_requests();
		start_engine(*a, widen("--engine load " + how).c_str());
		asked.clear();
		a->continue_learning();
		CHECK(a->load_wait_.end_id != 0);
		wait_load();
		const bool goes_on = how == "none";
		CHECK(a->learning_ == goes_on && asked_for("learn.load_failed") == !goes_on);
		if (a->learning_ != goes_on) std::printf("  (load %s)\n", how.c_str());
		CHECK(!a->book_held() || goes_on);
	}
	a->eng_[0].proc.close(0);
	for (const std::wstring &f : {book, dev}) DeleteFileW(f.c_str());
}

// A move after the end of the time of its side, before the next tick of the clock: that side has lost on time (not the
// other one). The computer's move is then not played; a move of the person stops the game there. A move in time is played.
static void test_clock_late_move()
{
	const int f5 = parse_square("f5"), d6 = parse_square("d6");
	auto game = [](bool person_late) {
		auto a = make_app();
		a->play_mode_ = PlayMode::HumanBlack;
		a->game_clock_ = true;
		a->clock_left_ms_[0] = a->clock_left_ms_[1] = 60000;
		a->clock_side_ = kBlack;
		a->clock_t0_ = std::chrono::steady_clock::now();
		if (person_late) a->clock_left_ms_[kBlack] = 50;
		return a;
	};
	// the person's move, late: not played (the move chosen, played by its key)
	{
		auto a = game(true);
		Sleep(100);
		a->selected_sq_ = f5;
		a->do_action(Action::PlayCand);
		CHECK(a->game_.size() == 0);
		CHECK(logged(*a, lang::t("play.time_out_black")) && !logged(*a, lang::t("play.time_out_white")));
		CHECK(a->play_mode_ == PlayMode::Free && a->clock_side_ < 0);
	}
	// ... played by a way that does not look at the clock first: the same side has lost on time
	{
		auto a = game(true);
		Sleep(100);
		CHECK(a->game_.play(f5));
		a->position_changed();
		CHECK(logged(*a, lang::t("play.time_out_black")) && !logged(*a, lang::t("play.time_out_white")));
		CHECK(a->play_mode_ == PlayMode::Free && a->clock_side_ < 0);
	}
	// the computer's move, late: not played
	{
		auto a = game(false);
		a->game_.play(f5);
		a->clock_side_ = kWhite;
		a->clock_left_ms_[kWhite] = 50;
		a->clock_t0_ = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
		a->com_pos_ = key_of(a->game_.now());
		a->com_played(d6);
		CHECK(a->game_.size() == 1 && logged(*a, lang::t("play.time_out_white")) && !logged(*a, lang::t("play.time_out_black")));
		CHECK(a->play_mode_ == PlayMode::Free);
	}
	// in time: played, the clock goes to the other side
	{
		auto a = game(false);
		a->game_.play(f5);
		a->clock_side_ = kWhite;
		a->com_pos_ = key_of(a->game_.now());
		a->com_played(d6);
		CHECK(a->game_.size() == 2 && a->clock_side_ == kBlack && !logged(*a, lang::t("play.time_out_white")));
		a->set_play_mode(PlayMode::Free);
	}
}

// The missing lines written as games and read by the list again: the same start (its board and side to move, also
// when it is not the usual one), the same moves and the same end. From the usual start the lines stay moves only.
static void test_missing_written()
{
	const std::wstring file = make_app()->temp_dir_ + L"ng-missing-written.txt";
	auto first = [](const Position &p) { return std::countr_zero(p.moves()); };
	for (const bool usual : {false, true}) {
		auto a = make_app();
		Game g;
		Position start;
		if (!usual) {  // a start set by hand (here the position after f5 d6 c3: white to move)
			Game s;
			replay(s, Position{}, parse_moves("f5d6c3").moves);
			start = s.now();
		}
		replay(g, start, parse_moves(usual ? "f5d6" : "d3").moves);
		g.go_to(g.size());
		a->game_ = g;
		// a missing line from the position shown: two moves, then its leaf
		Game h = g;
		MissingLine ml;
		for (int k = 0; k < 2; ++k) {
			ml.moves.push_back(first(h.now()));
			CHECK(h.play(ml.moves.back()));
		}
		ml.leaf = first(h.now());
		CHECK(h.play(ml.leaf));
		a->missing_.lines.push_back(ml);
		a->missing_.pos = key_of(g.now());
		CHECK(a->write_missing(file));
		GameList list;
		read_list(file, list);
		CHECK(list.size() == 1);
		if (list.size() == 1) {
			const auto mv = list.moves(0);
			CHECK(list.start(0) == start && static_cast<int>(mv.size()) == h.size());
			Game r;
			replay(r, list.start(0), std::vector<int>(mv.begin(), mv.end()));
			CHECK(r.now() == h.now());
		}
		std::string text;
		if (FILE *f = _wfsopen(file.c_str(), L"rb", _SH_DENYNO)) {
			for (int c; (c = std::fgetc(f)) != EOF;) text += static_cast<char>(c);
			std::fclose(f);
		}
		CHECK(usual == text.starts_with("f5d6"));
	}
	DeleteFileW(file.c_str());
}

// Answers that are not whole: a book analysis that ends with an error is not done (not kept as analysed), is not asked
// again by itself and its cells wait no longer, and Recompute asks it again; a hint that ended without some moves: their
// cells wait no longer; the book lines asked again before the first answer: only the answer of the last is taken.
static void test_answers_not_whole()
{
	const int f5 = parse_square("f5");
	{
		auto a = make_app();
		start_engine(*a);
		a->show_eval_ = a->use_book_ = true;
		a->count_ = false;
		a->request_analysis();
		const int values = a->values_id_;
		CHECK(values != 0);
		const std::string id = std::to_string(values);
		feed(*a, "!@begin id=" + id + " ply=0 turn=black moves=4 book=1\n!@move id=" + id + " sq=f5 book=1 value=4 level=4\n");
		CHECK(a->cache_.get(a->game_.now()).find(f5)->in_book);
		CHECK(a->cell_view(f5).has_value && a->cell_view(f5).value == 4);
		CHECK(!a->cache_.get(a->game_.now()).values_done);
		a->opening_until_ = 20;
		a->play_mode_ = PlayMode::HumanWhite;
		a->opening_ = Opening::BookBest;
		a->com_think();
		CHECK(a->com_waiting_book_ && a->com_book_move_ == kNoMove);
		a->play_mode_ = PlayMode::Free;
		a->com_stop();
		feed(*a, "!@error id=" + id + " memory=1\n!@end id=" + id + " error=1\n");
		const PosInfo &info = a->cache_.get(a->game_.now());
		CHECK(!info.values_done && !info.book_done && info.book_failed && !info.find(f5)->in_book);
		CHECK(a->values_id_ == 0 && a->book_id_ == 0 && a->graph_id_ == 0 && !a->cell_view(f5).pending);
		a->script_wait_ = App::ScriptWait::Analysis;  // a script waiting for the analysis does not wait for it any more
		CHECK(!a->script_condition());
		a->script_wait_ = App::ScriptWait::None;
		a->request_analysis();
		CHECK(a->values_id_ == 0 && a->book_id_ == 0);
		a->on_command(cmd::Recompute);
		CHECK(a->values_id_ != 0 && !a->cache_.get(a->game_.now()).book_failed);
		a->eng_[0].proc.close(0);
	}
	{
		auto a = make_app();
		start_search_engine(*a);
		a->show_eval_ = true;
		PosInfo &info = a->cache_.get(a->game_.now());
		MoveEval *d3 = info.find(parse_square("d3"));
		d3->searched = true;
		d3->score = 0;
		d3->depth = 10;
		info.search_level = a->level_;
		CHECK(a->cell_view(f5).pending);  // (the hint goes on)
		info.search_done = true;          // it has ended without f5
		CHECK(!a->cell_view(f5).pending && a->cell_view(parse_square("d3")).has_value);
		a->eng_[1].proc.close(0);
	}
	{
		auto a = make_app();
		start_engine(*a);
		CHECK(a->ask_book_lines(0, 60, 10, false));
		const int one = a->list_book_id_;
		CHECK(!a->ask_book_lines(0, 60, 10, false) && a->list_book_id_ == one);  // (not again before its answer)
		// an answer of book lines asked before (not the last): not taken
		const int old = a->new_id();
		a->requests_[old] = {Request::ListBook, key_of(a->game_.now())};
		feed(*a, "!@end id=" + std::to_string(old) + " lines=0 written=0 ms=0\n");
		CHECK(a->list_book_id_ == one);
		feed(*a, "!@end id=" + std::to_string(one) + " error=1\n");
		CHECK(a->list_book_id_ == 0);
		CHECK(a->ask_book_lines(0, 60, 10, false));
		const int two = a->list_book_id_;
		CHECK(two != one && a->book_lines_file(two) != a->book_lines_file(one));  // (a file of its own)
		auto wait_list = [&] {
			const ULONGLONG end = GetTickCount64() + 10000;
			while (a->task_busy_ && GetTickCount64() < end) {
				MSG m{};
				if (PeekMessageW(&m, a->hwnd_, WM_TASK, WM_TASK, PM_REMOVE)) a->task_ended();
				Sleep(1);
			}
			CHECK(!a->task_busy_);
		};
		const std::uint8_t move = static_cast<std::uint8_t>(f5);
		a->list_.add(Position{}, std::span<const std::uint8_t>(&move, 1));
		feed(*a, "!@end id=" + std::to_string(two) + " lines=1 written=1 ms=0\n");
		wait_list();
		CHECK(a->list_.size() == 1);  // missing promised output, keep the list
		CHECK(a->ask_book_lines(0, 60, 10, false));
		feed(*a, "!@end id=" + std::to_string(a->list_book_id_) + " lines=0 written=0 ms=0\n");
		wait_list();
		CHECK(a->list_.size() == 0);  // successful empty result
		a->eng_[0].proc.close(0);
	}
}

// The moves on the lines of the openings are marked: 2 the move makes an opening, 1 it is on the way to one; the same
// in every orientation, whether the values are shown or not, and not when the setting is off.
static void test_opening_marks()
{
	auto a = make_app();
	const std::wstring path = a->temp_dir_ + L"ng-openings-test.ini";
	FILE *f = nullptr;
	CHECK(_wfopen_s(&f, path.c_str(), L"wb") == 0 && f);
	if (f) {
		const std::string text = "// a note=F5\n虎=F5D6C3D3C4\nイエス流=F5D6C3D3C4B3\nクラシック=F5D6C3D3C4B3C5\nAubrey=F5D6C3D3C4B3D2F4\n";
		fwrite(text.data(), 1, text.size(), f);
		fclose(f);
	}
	CHECK(a->openings_.load(path) == 4);
	auto mark = [&](const char *sq) { return a->cell_view(parse_square(sq)).opening; };
	CHECK(mark("f5") == 1 && mark("d3") == 1 && mark("c4") == 1 && mark("e6") == 1);  // (the same by a symmetry)
	for (const char *mv : {"f5", "d6", "c3", "d3", "c4"}) a->game_.play(parse_square(mv));
	CHECK(mark("b3") == 2);
	a->game_.play(parse_square("b3"));
	CHECK(mark("c5") == 2 && mark("d2") == 1 && mark("d7") == 0);
	a->show_eval_ = false;
	CHECK(mark("c5") == 2);
	std::wstring err;
	CHECK(a->script_command("openingmarks off", 1, &err));
	CHECK(mark("c5") == 0 && mark("d2") == 0);
	CHECK(a->script_command("openingmarks on", 1, &err));
	// the name under the board: the position is the opening, then the name stays after it
	CHECK(a->openings_.name_at(a->game_) && *a->openings_.name_at(a->game_) == L"イエス流");
	CHECK(a->openings_.mark(a->game_.now()) == 2);
	a->game_.play(parse_square("d7"));
	CHECK(a->openings_.name_at(a->game_) && *a->openings_.name_at(a->game_) == L"イエス流");
	CHECK(a->openings_.mark(a->game_.now()) == 0);
	// the same line turned by a symmetry of the initial position
	a->game_ = Game{};
	const int s = 4;
	for (const char *mv : {"f5", "d6", "c3", "d3", "c4", "b3"}) a->game_.play(symmetric_square(parse_square(mv), s));
	CHECK(a->cell_view(symmetric_square(parse_square("c5"), s)).opening == 2);
	CHECK(a->cell_view(symmetric_square(parse_square("d2"), s)).opening == 1);
	DeleteFileW(path.c_str());
}

// The row above the graph: the text box shows the moves up to the position, what is typed stays until Enter or Esc,
// Enter loads it; it goes away with the setting and with the panel, and takes room from the table and the graph.
// The colors of the stages 3 (blue) and 4 (orange), and the light of the bands crossing the numbers: white, but the
// color of the number itself on stage 4 (white bands made its color pale)
static void test_stage_colors()
{
	auto same = [](const Color &c, std::uint32_t hex) {
		const Color e = rgb(hex);
		return std::abs(c.r - e.r) < 1e-4f && std::abs(c.g - e.g) < 1e-4f && std::abs(c.b - e.b) < 1e-4f;
	};
	for (const Design d : {Design::Standard, Design::Paw}) {
		const Theme &th = theme(d);
		CHECK(same(th.stage[3].top, 0x8ec5ff) && same(th.stage[3].mid, 0x155dfc) && same(th.stage[3].bottom, 0x1447e6));
		CHECK(same(th.stage[3].glow, 0x51a2ff));
		CHECK(same(th.stage[4].top, 0xffb86a) && same(th.stage[4].mid, 0xff6900) && same(th.stage[4].bottom, 0xca3500));
		CHECK(same(th.stage[4].glow, 0xff8904));
		CHECK(same(stage_band(th, 4), 0xffb86a));
		for (int k : {3, 5, 6, 7}) CHECK(same(stage_band(th, k), 0xffffff));
	}
}

// The ranges of the empty squares the levels of the engine read to the end (from the most empty squares, with the
// probability of each), and the switch of their lines on the graph
static void test_end_ranges()
{
	auto is = [](int level, const std::vector<EndRange> &want) { return end_ranges(level) == want; };
	CHECK(is(0, {}));
	CHECK(is(1, {{2, 100}}));
	CHECK(is(10, {{20, 100}}));
	CHECK(is(12, {{24, 98}, {21, 100}}));
	CHECK(is(18, {{27, 87}, {24, 98}, {21, 100}}));
	CHECK(is(21, {{30, 87}, {27, 98}, {24, 100}}));
	CHECK(is(24, {{33, 73}, {30, 95}, {27, 99}, {24, 100}}));
	CHECK(is(27, {{33, 87}, {30, 98}, {27, 100}}));
	CHECK(is(29, {{36, 73}, {33, 95}, {30, 99}, {27, 100}}));
	CHECK(is(31, {{36, 87}, {33, 98}, {30, 100}}));
	CHECK(is(33, {{39, 73}, {36, 95}, {33, 99}, {30, 100}}));
	CHECK(is(35, {{39, 87}, {36, 98}, {33, 99}, {30, 100}}));
	CHECK(is(40, {{49, 73}, {46, 87}, {43, 95}, {40, 98}, {37, 99}, {34, 100}}));
	CHECK(is(52, {{60, 73}, {58, 87}, {55, 95}, {52, 98}, {49, 99}, {46, 100}}));
	CHECK(is(55, {{60, 87}, {58, 95}, {55, 98}, {52, 99}, {49, 100}}));
	CHECK(is(60, {{60, 100}}));

	auto a = make_app();
	std::wstring err;
	CHECK(a->graph_end_);
	a->on_command(cmd::GraphEndShow);
	CHECK(!a->graph_end_);
	a->save_config();
	CHECK(a->ini_.get("view", "graph_end") == "0");
	CHECK(a->script_command("graphend on", 1, &err) && a->graph_end_);
	CHECK(a->script_command("graphend off", 1, &err) && !a->graph_end_);
	CHECK(!a->script_command("graphend 2", 1, &err));
}

static void test_record_box()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1200, 800, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->create_record_box();
	const HWND edit = a->record_edit_;
	CHECK(edit != nullptr);
	if (!edit) return;
	a->layout();
	const Layout &L = a->lay_;
	CHECK(L.record.bottom > L.record.top && L.record.top >= L.splitter.bottom && L.record.bottom <= L.graph.top);
	CHECK(L.record_text.right <= L.record_copy.left && L.record_copy.right <= L.record_paste.left && L.record_paste.right <= L.record.right);
	auto shown = [&] { return (GetWindowLongPtrW(edit, GWL_STYLE) & WS_VISIBLE) != 0; };
	auto text = [&] {
		a->sync_record_box();
		wchar_t b[256];
		GetWindowTextW(edit, b, 256);
		return std::wstring(b);
	};
	auto type = [&](const wchar_t *s) {
		SetWindowTextW(edit, s);
		SendMessageW(edit, EM_SETMODIFY, TRUE, 0);
	};
	CHECK(shown());
	CHECK(text().empty());
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	CHECK(text() == L"f5d6c3");
	a->game_.go_to(2);
	CHECK(text() == L"f5d6");
	// what is typed stays while the game moves, Enter loads it
	type(L"f5f6");
	a->game_.go_to(3);
	CHECK(text() == L"f5f6");
	SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
	CHECK(a->game_.size() == 2 && a->game_.moves()[1] == parse_square("f6"));
	CHECK(text() == L"f5f6");
	// not moves: nothing happens and the text stays to be corrected
	type(L"xyz");
	SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
	CHECK(a->game_.size() == 2 && text() == L"xyz");
	// Esc: the moves of the game again
	SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
	CHECK(text() == L"f5f6");
	// leaving the box for the window (a click on the board): the same
	type(L"f5");
	SendMessageW(edit, WM_KILLFOCUS, reinterpret_cast<WPARAM>(a->hwnd_), 0);
	CHECK(text() == L"f5f6");
	CHECK(!a->record_resumes());
	// to another window (another program by Alt+Tab, a message box): what was typed stays, and the keys come back to
	// the box when the window has them again (once)
	type(L"f5");
	SendMessageW(edit, WM_KILLFOCUS, 0, 0);
	CHECK(text() == L"f5" && SendMessageW(edit, EM_GETMODIFY, 0, 0));
	CHECK(a->record_resumes() && !a->record_resumes());
	const HWND other = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
	SendMessageW(edit, WM_KILLFOCUS, reinterpret_cast<WPARAM>(other), 0);
	CHECK(text() == L"f5");
	DestroyWindow(other);
	// the box takes them again: then not twice
	SendMessageW(edit, WM_SETFOCUS, 0, 0);
	CHECK(!a->record_resumes());
	SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
	CHECK(text() == L"f5f6");
	// not when the moves were read in the meantime (the keys go to the board after it), nor to a box hidden
	SendMessageW(edit, WM_KILLFOCUS, 0, 0);
	CHECK(a->record_take("f5f6"));
	CHECK(!a->record_resumes());
	SendMessageW(edit, WM_KILLFOCUS, 0, 0);
	ShowWindow(edit, SW_HIDE);
	CHECK(!a->record_resumes());
	ShowWindow(edit, SW_SHOWNA);
	// Enter with nothing typed does not cut the game at the position shown
	a->game_.go_to(1);
	CHECK(text() == L"f5");
	SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
	CHECK(a->game_.size() == 2 && a->game_.cursor() == 1);
	// while a position is set up, nothing comes in
	a->editing_ = true;
	CHECK(!a->record_take("f5d6c3"));
	CHECK(a->game_.size() == 2);
	a->editing_ = false;
	// the commands of a script
	std::wstring err;
	CHECK(a->script_command("recordtext f5d6c3d3", 1, &err));
	CHECK(a->game_.size() == 4 && text() == L"f5d6c3d3");
	CHECK(!a->script_command("recordtext xyz", 1, &err));
	CHECK(a->game_.size() == 4);
	// capitals: the text given out only, it reads back, and what the engines are told stays as it was
	CHECK(a->script_command("uppermoves on", 1, &err));
	CHECK(a->upper_moves_ && a->record_text() == L"F5D6C3D3" && text() == L"F5D6C3D3");
	CHECK(a->game_.to_text(true) == "f5d6c3d3");
	type(L"F5D6");
	SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
	CHECK(a->game_.size() == 2 && text() == L"F5D6");
	a->game_.go_to(1);
	CHECK(text() == L"F5");
	a->game_.go_to(2);
	a->on_command(cmd::UpperMoves);
	CHECK(!a->upper_moves_ && a->record_text() == L"f5d6" && text() == L"f5d6");
	CHECK(!a->script_command("uppermoves maybe", 1, &err));
	const float graph_h = L.graph.bottom - L.graph.top, table_h = L.table.bottom - L.table.top;
	CHECK(a->script_command("recordbox off", 1, &err));
	CHECK(!a->record_box_ && !shown());
	CHECK(L.record.bottom <= L.record.top);
	CHECK(L.graph.bottom - L.graph.top >= graph_h && L.table.bottom - L.table.top >= table_h);
	CHECK(a->script_command("recordbox on", 1, &err));
	CHECK(a->record_box_ && shown());
	CHECK(!a->script_command("recordbox maybe", 1, &err));
	// the panel takes the row with it
	a->on_command(cmd::TogglePanel);
	CHECK(!shown());
	a->on_command(cmd::TogglePanel);
	CHECK(shown());
	// hidden while the keys are in another window: what was typed goes (the moves of the game again), and the keys do
	// not come back to it
	type(L"f5f4");
	SendMessageW(edit, WM_KILLFOCUS, 0, 0);
	a->on_command(cmd::TogglePanel);
	CHECK(!shown() && !SendMessageW(edit, EM_GETMODIFY, 0, 0) && !a->record_resume_);
	a->on_command(cmd::TogglePanel);
	CHECK(shown() && text() == L"f5d6" && !a->record_resumes());
	type(L"f5f4");
	SendMessageW(edit, WM_KILLFOCUS, 0, 0);
	CHECK(a->script_command("recordbox off", 1, &err) && !shown());
	CHECK(a->script_command("recordbox on", 1, &err) && text() == L"f5d6");
	// the font and the brush of the box, the last ones too, go with the app (after the window, as at the end of run):
	// deleting them again fails then (GetObjectType still answers OBJ_FONT for a font deleted)
	const HDC dc = GetDC(edit);
	a->record_color(dc);
	ReleaseDC(edit, dc);
	const HGDIOBJ font = a->record_font_, brush = a->record_brush_;
	CHECK(font && brush && GetObjectType(font) == OBJ_FONT && GetObjectType(brush) == OBJ_BRUSH);
	DestroyWindow(a->hwnd_);
	a.reset();
	CHECK(!DeleteObject(font));
	CHECK(!DeleteObject(brush));
}

// The line between the table and the graph, dragged: its lower edge stays under the mouse, with the rows of the
// bookmarks and of the moves above the graph or without them.
static void test_graph_drag()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1200, 800, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->create_record_box();
	for (const bool marks : {false, true})
		for (const bool rec : {false, true}) {
			a->bookmarks_shown_ = marks;
			a->record_box_ = rec;
			a->graph_ratio_ = 0.34f;
			a->layout();
			const Layout &L = a->lay_;
			CHECK((L.bookmarks.bottom > L.bookmarks.top) == marks && (L.record.bottom > L.record.top) == rec);
			const int x = static_cast<int>((L.splitter.left + L.splitter.right) / 2);
			const int y0 = static_cast<int>((L.splitter.top + L.splitter.bottom) / 2);
			a->on_mouse_down(x, y0, false, false);
			CHECK(a->drag_ == App::Drag::Graph);
			for (const int y : {y0 - 60, y0 + 40, y0 - 10}) {
				a->on_mouse_move(x, y);
				CHECK(std::abs(L.splitter.bottom - y) <= 1);
			}
			a->on_mouse_up(x, y0 - 10);
			CHECK(a->drag_ == App::Drag::None);
		}
}

// Every level of Edax (0 to 60) can be chosen.
static void test_levels()
{
	auto a = make_app();
	std::wstring err;
	CHECK(a->script_command("level 0", 1, &err) && a->level_ == 0);
	CHECK(a->script_command("level 60", 1, &err) && a->level_ == 60);
	CHECK(a->script_command("level 33", 1, &err) && a->level_ == 33);
	CHECK(!a->script_command("level 61", 1, &err) && a->level_ == 33);
}

// The settings a script turns on and off, each as its menu command does; a word other than on or off is refused.
static void test_script_switches()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1200, 800, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	const struct {
		const char *name;
		bool App::*flag;
	} switches[] = {{"book", &App::use_book_},          {"eval", &App::show_eval_},          {"numbers", &App::move_numbers_},
	                {"pv", &App::pv_on_board_},         {"precision", &App::precision_},     {"bookmarks", &App::bookmarks_shown_},
	                {"openingmarks", &App::opening_marks_}, {"recordbox", &App::record_box_}, {"graphend", &App::graph_end_},
	                {"uppermoves", &App::upper_moves_}, {"decimals", &App::decimals_},   {"ponder", &App::ponder_},
	                {"keep-hash", &App::keep_hash_}};
	std::wstring err;
	for (const auto &[name, flag] : switches) {
		for (const bool on : {true, false, false, true})
			CHECK(a->script_command(std::string(name) + (on ? " on" : " off"), 1, &err) && (*a).*flag == on);
		err.clear();
		CHECK(!a->script_command(std::string(name) + " maybe", 1, &err) && (*a).*flag && err == lang::t("script.on_off"));
	}
	// another engine while the book learns (started from the menu): the line fails, the kind of the engine stays (the
	// engines are not started again), and no box stops the script
	int asked = 0;
	a->message_hook_ = [&](const std::wstring &, UINT) {
		++asked;
		return IDOK;
	};
	a->kind_ = EngineKind::Nikque18;  // (the default is newedax)
	a->learning_ = true;
	err.clear();
	CHECK(!a->script_command("engine newedax", 1, &err) && err == lang::t("learn.busy"));
	CHECK(a->kind_ == EngineKind::Nikque18 && asked == 0);
	a->learning_ = false;
}

// The small helpers of the files: a filter of the file dialogs (the words and the patterns, then all files, each part
// ending with a null), the name of a file without its folders, a file that is there (not a folder), small letters.
static void test_file_helpers()
{
	using namespace std::string_literals;
	CHECK(file_filter("filter.games", L"*.txt") == lang::t("filter.games") + L" (*.txt)\0*.txt\0"s + lang::t("filter.all") + L"\0*.*\0"s);
	CHECK(file_filter("filter.books", L"*.dat;*.dev*") ==
	      lang::t("filter.books") + L" (*.dat;*.dev*)\0*.dat;*.dev*\0"s + lang::t("filter.all") + L"\0*.*\0"s);
	CHECK(file_name(L"D:\\a b\\c.txt") == L"c.txt" && file_name(L"d/e.dat") == L"e.dat" && file_name(L"f.dat") == L"f.dat");
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	CHECK(file_exists(self) && !file_exists(self + L".none") && !file_exists(tmp));
	CHECK(lower("Book DEVIATE2 X5") == "book deviate2 x5");
	// the numbers in groups of three (the counts of the panel too): the sign is not in a group
	CHECK(lang::number(0) == L"0" && lang::number(999) == L"999" && lang::number(1000) == L"1,000" && lang::number(1234567) == L"1,234,567");
	CHECK(lang::number(-1) == L"-1" && lang::number(-100) == L"-100" && lang::number(-123456) == L"-123,456");
	CHECK(lang::number(LLONG_MIN) == L"-9,223,372,036,854,775,808" && lang::number(LLONG_MAX) == L"9,223,372,036,854,775,807");
	// a field of a number of the small windows: as the fields were set one by one
	const FormField n = number_field(L"depth", 36, 1, 60, L"note"), m = number_field(L"level", -1, -1, 60);
	CHECK(n.kind == FormField::Number && n.label == L"depth" && n.text == L"36" && n.lo == 1 && n.hi == 60 && n.note == L"note");
	CHECK(m.text == L"-1" && m.lo == -1 && m.note.empty() && m.choices.empty() && !m.control && !m.slider);
	// the other kinds of fields, the same way
	const FormField s = slider_field(L"level", 21, 0, 60, L"note"), x = text_field(L"seed", L"12", L"n");
	CHECK(s.kind == FormField::Slider && s.label == L"level" && s.text == L"21" && s.lo == 0 && s.hi == 60 && s.note == L"note");
	CHECK(x.kind == FormField::Text && x.label == L"seed" && x.text == L"12" && x.note == L"n" && x.lo == 0 && x.hi == 0);
	const FormField c = choice_field(L"from", {L"a", L"b"}, 1, L"c"), k = check_field(L"follow", true);
	CHECK(c.kind == FormField::Choice && c.label == L"from" && (c.choices == std::vector<std::wstring>{L"a", L"b"}) && c.choice == 1);
	CHECK(c.note == L"c" && c.text.empty() && !c.checked);
	CHECK(k.kind == FormField::Check && k.label == L"follow" && k.checked && k.note.empty() && k.choices.empty() && k.choice == 0);
}

// The names of files in config.ini and in scripts: the engine folder, its files and the book, the files of a script,
// and the script run at the start, the file of the opening names and the folder of the screenshots, are as they are
// with a drive or "\\" at their start, else in the folder they belong to (the last three: next to the exe).
static void test_file_places()
{
	auto a = make_app();
	const std::wstring exe = a->exe_dir_;
	a->ini_.set("nikque", "dir", "D:\\e n");
	CHECK(a->engine_dir(EngineKind::Nikque18) == L"D:\\e n");
	a->ini_.set("nikque", "dir", "\\\\srv\\e");
	CHECK(a->engine_dir(EngineKind::Nikque18) == L"\\\\srv\\e");
	a->ini_.set("nikque", "dir", "エンジン");
	const std::wstring dir = exe + L"\\" + widen("エンジン");
	CHECK(a->engine_dir(EngineKind::Nikque18) == dir);
	a->ini_.set("nikque", "exe", "w.exe");
	CHECK(a->engine_exe(EngineKind::Nikque18) == dir + L"\\w.exe");
	a->ini_.set("nikque", "exe", "C:\\w.exe");
	CHECK(a->engine_exe(EngineKind::Nikque18) == L"C:\\w.exe");
	a->ini_.set("nikque", "eval", "d\\e.dat");
	CHECK(a->engine_eval(EngineKind::Nikque18) == dir + L"\\d\\e.dat");
	a->ini_.set("nikque", "eval", "");
	CHECK(a->engine_eval(EngineKind::Nikque18) == dir + L"\\data\\eval.dat");
	a->kind_ = EngineKind::Nikque18;
	CHECK(a->book_file() == dir + L"\\data\\book.dat");
	a->ini_.set("nikque", "book", "b.dat");
	CHECK(a->book_file() == dir + L"\\b.dat");
	a->ini_.set("nikque", "book", "\\\\srv\\b.dat");
	CHECK(a->book_file() == L"\\\\srv\\b.dat");
	a->ini_.set("nikque", "book", "//srv/share/b.dat");
	CHECK(a->book_file() == L"//srv/share/b.dat");
	a->ini_.set("nikque", "book", "x:b.dat");
	CHECK(a->book_file() == dir + L"\\x:b.dat");

	CHECK(a->images_dir() == exe + L"\\screenshots");
	RemoveDirectoryW((exe + L"\\screenshots").c_str());
	a->ini_.set("view", "screenshot_dir", "ng-app-test-shots");
	CHECK(a->images_dir() == exe + L"\\ng-app-test-shots");
	RemoveDirectoryW((exe + L"\\ng-app-test-shots").c_str());
	a->ini_.set("view", "screenshot_dir", narrow(exe + L"ng-app-test-shots2"));
	CHECK(a->images_dir() == exe + L"ng-app-test-shots2");
	RemoveDirectoryW((exe + L"ng-app-test-shots2").c_str());
	// (a name of a share of the network would be looked for there: one of this computer, as "\\" begins it)
	const std::wstring shots = L"\\\\?\\" + exe + L"ng-app-test-shots4";
	a->ini_.set("view", "screenshot_dir", narrow(shots));
	CHECK(a->images_dir() == shots && GetFileAttributesW(shots.c_str()) != INVALID_FILE_ATTRIBUTES);
	RemoveDirectoryW(shots.c_str());
	// [script] startup and [view] opening_file
	CHECK(a->from_exe_dir("\\\\srv\\s.txt") == L"\\\\srv\\s.txt" && a->from_exe_dir("C:\\s.txt") == L"C:\\s.txt");
	CHECK(a->from_exe_dir("s.txt") == exe + L"\\s.txt" && a->from_exe_dir("d\\s.txt") == exe + L"\\d\\s.txt");

	std::wstring err;
	CHECK(a->script_command("savelog ng-app-test-1.log", 1, &err) && file_exists(exe + L"\\ng-app-test-1.log"));
	a->script_dir_ = a->temp_dir_ + L"ng-app-test-dir";
	CreateDirectoryW(a->script_dir_.c_str(), nullptr);
	CHECK(a->script_command("savelog \"ng-app-test-2.log\"", 1, &err) && file_exists(a->script_dir_ + L"\\ng-app-test-2.log"));
	CHECK(a->script_command("savelog " + narrow(exe) + "ng-app-test-3.log", 1, &err) && file_exists(exe + L"ng-app-test-3.log"));
	for (const wchar_t *f : {L"\\ng-app-test-1.log", L"ng-app-test-3.log"}) DeleteFileW((exe + f).c_str());
	DeleteFileW((a->script_dir_ + L"\\ng-app-test-2.log").c_str());
	RemoveDirectoryW(a->script_dir_.c_str());
}

// The positions of the game are searched in the background from the end (backward) or from the start (forward).
static void test_forward_analysis()
{
	auto a = make_app();
	start_search_engine(*a);
	a->show_eval_ = true;
	for (const char *mv : {"f5", "d6", "c3", "d3"}) a->game_.play(parse_square(mv));
	PosInfo &shown = a->cache_.get(a->game_.now());  // the position shown is known: the background goes on
	shown.search_done = true;
	shown.search_level = a->level_;
	std::wstring err;
	CHECK(a->script_command("analysis forward", 1, &err));
	CHECK(a->hint_busy_ && a->hint_pos_ == key_of(a->game_.at(0)));
	a->stop_search(1);
	CHECK(a->script_command("analysis backward", 1, &err));
	CHECK(a->hint_busy_ && a->hint_pos_ == key_of(a->game_.at(a->game_.size() - 1)));
	a->stop_search(1);
	CHECK(a->script_command("analysis off", 1, &err));
	CHECK(!a->hint_busy_);
}

// "Stop the background work" also stops the book analyses (the precision stages, the points of the graph) and the
// search of the other positions; nothing starts again before the position changes.
static void test_stop_background()
{
	auto a = make_app();
	start_engine(*a);
	a->show_eval_ = a->use_book_ = true;
	a->count_ = false;
	a->game_.play(parse_square("f5"));
	a->request_analysis();
	answer_values(*a);
	const int book = a->book_id_;
	CHECK(book != 0);
	a->on_command(cmd::TaskCancel);
	CHECK(a->book_id_ == 0 && a->stopped_.count(book));
	feed(*a, "!@cancel id=" + std::to_string(book) + "\n");
	CHECK(a->book_id_ == 0 && a->graph_id_ == 0 && a->requests_.empty());
	a->game_.play(parse_square("d6"));
	a->position_changed();
	answer_values(*a);
	CHECK(a->book_id_ != 0);
	// stopped before the rest was asked: the position shown is asked all the same
	a->on_command(cmd::TaskCancel);
	a->game_.play(parse_square("c3"));
	a->background_paused_ = true;
	a->request_analysis();
	answer_values(*a);
	CHECK(a->book_id_ != 0 && a->graph_id_ == 0);
}

// The kept lines (bookmarks) are chosen from their pictures above the graph: "bookmark <n>" shows the n-th one.
static void test_bookmarks()
{
	auto a = make_app();
	a->kept_.clear();
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->keep_now(true);
	a->set_game(Game{}, true);
	std::wstring err;
	CHECK(a->script_command("bookmark 1", 1, &err));
	CHECK(a->game_.size() == 3 && a->game_.cursor() == 3);
	CHECK(!a->script_command("bookmark 2", 1, &err));
	// asked again: at the same place it stays one, at another place of the same line it is a new one
	CHECK(a->script_command("keep", 1, &err) && a->kept_.size() == 1);
	a->game_.go_to(1);
	CHECK(a->script_command("keep", 1, &err) && a->kept_.size() == 2 && a->kept_[1].cursor == 1);
	CHECK(a->script_command("bookmark 1", 1, &err) && a->game_.cursor() == 3);
	CHECK(!a->script_command("tab kept", 1, &err));  // the tab of the kept lines is gone
	a->kept_.clear();
}

// A bookmark asked for stays where it was asked: when the same game goes away from another place, that place is kept
// as another one (a line kept by itself follows the place). Which ones were asked for is kept in kept.txt.
static void test_bookmark_asked()
{
	auto a = make_app();
	a->kept_.clear();
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->game_.go_to(1);
	a->keep_now(false);
	a->game_.go_to(3);
	a->set_game(Game{}, true);
	CHECK(a->kept_.size() == 2 && a->kept_[0].cursor == 1 && a->kept_[1].cursor == 3);
	CHECK(a->kept_[0].asked && !a->kept_[1].asked);
	// kept by itself: its place follows
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->game_.go_to(2);
	a->set_game(Game{}, true);
	CHECK(a->kept_.size() == 2 && a->kept_[1].cursor == 2);
	a->kept_.clear();
	a->load_kept();
	CHECK(a->kept_.size() == 2 && a->kept_[0].cursor == 1 && a->kept_[1].cursor == 2);
	CHECK(a->kept_[0].asked && !a->kept_[1].asked);
	// bookmarked where it was kept by itself: asked from then on
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->game_.go_to(2);
	a->keep_now(false);
	CHECK(a->kept_.size() == 2 && a->kept_[1].asked);
	a->kept_.clear();
	a->save_kept();
}

// A right click on the picture of a bookmark selects it and opens its menu (to the position, compare, delete): it is
// not a move back.
static void test_bookmark_right_click()
{
	auto a = make_app();
	a->kept_.clear();
	for (const char *mv : {"f5", "d6", "c3"}) a->game_.play(parse_square(mv));
	a->keep_now(false);
	a->game_.go_to(1);
	a->keep_now(false);
	a->game_.go_to(3);
	CHECK(a->kept_.size() == 2);
	a->bookmarks_shown_ = true;
	a->lay_.panel = rect_f(480, 0, 1000, 700);
	a->lay_.bookmarks = rect_f(500, 300, 900, 360);
	a->kept_rects_ = {{0, rect_f(500, 300, 560, 360)}, {1, rect_f(570, 300, 630, 360)}};
	// (no screen: the menu, if it is shown, is closed by a timer of this thread)
	const UINT_PTR timer = SetTimer(nullptr, 0, 200, [](HWND, UINT, UINT_PTR, DWORD) { EndMenu(); });
	a->on_mouse_down(600, 330, true, false);
	KillTimer(nullptr, timer);
	CHECK(a->game_.cursor() == 3);
	CHECK(a->kept_sel_ == 1);
	a->on_command(cmd::KeptDelete);
	CHECK(a->kept_.size() == 1 && a->kept_[0].cursor == 3);
	a->kept_.clear();
}

// The engine of a new installation is newedax (from 0.4.1): the app before its settings are read, a config.ini without
// [engine] kind, and the config.ini of the distribution (res\default-config.ini). A kind written in config.ini stays.
static void test_engine_default()
{
	CHECK(App().kind_ == EngineKind::Newedax);
	auto a = make_app();
	const auto load = [&](const char *text) {
		FILE *f = nullptr;
		_wfopen_s(&f, a->ini_path_.c_str(), L"wb");
		CHECK(f != nullptr);
		if (f) {
			std::fputs(text, f);
			std::fclose(f);
		}
		a->kind_ = EngineKind::Nikque18;  // (not the value before)
		a->load_config();
	};
	load("[engine]\r\nsearch=1\r\n");
	CHECK(a->kind_ == EngineKind::Newedax);
	load("[engine]\r\nkind=nikque\r\n");
	CHECK(a->kind_ == EngineKind::Nikque18);
	load("[engine]\r\nkind=NikQue\r\n");
	CHECK(a->kind_ == EngineKind::Nikque18);
	load("[engine]\r\nkind=newedax\r\n");
	CHECK(a->kind_ == EngineKind::Newedax);
	load("[engine]\r\nkind=other\r\n");
	CHECK(a->kind_ == EngineKind::Newedax);
	DeleteFileW(a->ini_path_.c_str());
	// the config.ini of the distribution
	Ini dist;
	dist.load(src_dir + L"\\res\\default-config.ini");
	CHECK(dist.get("engine", "kind") == "newedax");
	lang::load(src_dir, "ja");  // (load_config read the words of the temporary folder)
}

// The C version is "nikque": the folder engines\nikque, the section [nikque], kind=nikque. A config.ini of 0.2.0 or
// before ([nikque18], kind=nikque18) is read as it is and saved with the new names; without engines\nikque, the folder
// engines\nikque18 of an older distribution is used. (Last: the words are read again from the folder of the test.)
static void test_engine_names()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"ng-app-test-engine";
	CreateDirectoryW(dir.c_str(), nullptr);
	{
		FILE *f = nullptr;
		_wfopen_s(&f, a->ini_path_.c_str(), L"wb");
		CHECK(f != nullptr);
		if (f) {
			std::fprintf(f, "[engine]\r\nkind=nikque18\r\n[nikque18]\r\ndir=%s\r\nexe=auto\r\n", narrow(dir).c_str());
			std::fclose(f);
		}
	}
	a->load_config();
	CHECK(a->kind_ == EngineKind::Nikque18);
	CHECK(a->engine_dir(EngineKind::Nikque18) == dir);
	CHECK(a->ini_.section("nikque18").empty() && !a->ini_.section("nikque").empty());
	a->save_config();
	CHECK(a->ini_.get("engine", "kind") == "nikque");
	// dir= empty: engines\nikque next to the exe, else engines\nikque18 when only that one is there
	const std::wstring e = a->exe_dir_ + L"\\engines";
	CreateDirectoryW(e.c_str(), nullptr);
	CreateDirectoryW((e + L"\\nikque18").c_str(), nullptr);
	a->ini_.set("nikque", "dir", "");
	CHECK(a->engine_dir(EngineKind::Nikque18) == e + L"\\nikque18");
	CreateDirectoryW((e + L"\\nikque").c_str(), nullptr);
	CHECK(a->engine_dir(EngineKind::Nikque18) == e + L"\\nikque");
	RemoveDirectoryW((e + L"\\nikque").c_str());
	RemoveDirectoryW((e + L"\\nikque18").c_str());
	RemoveDirectoryW(e.c_str());
	RemoveDirectoryW(dir.c_str());
	DeleteFileW(a->ini_path_.c_str());
}

// A game against the computer starts from the start position with the time of each side and the clock of Black,
// the game before kept as a bookmark; the next game of the computer against itself starts the same way (here the
// play engine cannot start, so the games stop there).
static void test_play_new_game()
{
	auto a = make_app();
	for (const char *mv : {"f5", "d6"}) a->game_.play(parse_square(mv));
	a->list_index_ = 3;
	a->clock_minutes_ = 5;
	const size_t kept = a->kept_.size();
	a->set_play_mode(PlayMode::HumanBlack);
	CHECK(a->play_mode_ == PlayMode::HumanBlack && a->game_.size() == 0 && a->list_index_ == -1 && a->kept_.size() == kept + 1);
	CHECK(a->game_clock_ && a->clock_left_ms_[0] == 300000 && a->clock_left_ms_[1] == 300000 && a->clock_side_ == kBlack);
	CHECK(play_bar_text(*a).starts_with(lang::t("play.human_black")));
	CHECK(logged(*a, lang::f("play.started", {lang::t("play.human_black"), std::to_wstring(a->com_level_)})));

	a->game_.play(parse_square("f5"));
	a->clock_left_ms_[0] = 1000;
	a->clock_minutes_ = 2;
	a->play_mode_ = PlayMode::Engines;
	a->engine_games_left_ = 2;
	a->game_end_done_ = true;
	CHECK(play_timer(*a, kTimerNextGame));
	CHECK(a->game_.size() == 0 && a->kept_.size() == kept + 1);
	CHECK(a->game_clock_ && a->clock_left_ms_[0] == 120000 && a->clock_left_ms_[1] == 120000);
	CHECK(a->play_mode_ == PlayMode::Free && a->clock_side_ == -1 && play_bar_text(*a).empty());
	DeleteFileW((a->exe_dir_ + L"\\kept.txt").c_str());
}

// The wheel over the table moves the rows of the tab shown three at a time (not before the first), over the row of the
// bookmarks one bookmark at a time (while it is shown), over the number X or Y that number.
static void test_wheel()
{
	auto a = make_app();
	a->lay_.table = {0, 100, 400, 300};
	a->lay_.bookmarks = {0, 300, 400, 360};
	a->bookmarks_shown_ = true;
	const struct {
		Tab tab;
		int App::*scroll;
	} tabs[] = {{Tab::Moves, &App::table_scroll_}, {Tab::Book, &App::missing_scroll_}, {Tab::Record, &App::table_scroll_},
	            {Tab::List, &App::list_scroll_}, {Tab::Tree, &App::tree_scroll_}};
	for (const auto &[tab, scroll] : tabs) {
		a->tab_ = tab;
		a->table_scroll_ = a->missing_scroll_ = a->list_scroll_ = a->tree_scroll_ = a->kept_scroll_ = 0;
		a->on_wheel(10, 299, -120);
		a->on_wheel(10, 100, -120);
		CHECK((*a).*scroll == 6);
		a->on_wheel(10, 200, 120);
		CHECK((*a).*scroll == 3);
		a->on_wheel(10, 200, 120);
		a->on_wheel(10, 200, 120);
		CHECK((*a).*scroll == 0);
		a->on_wheel(10, 300, -120);
		a->on_wheel(10, 99, -120);
		CHECK(a->kept_scroll_ == 1 && a->table_scroll_ + a->missing_scroll_ + a->list_scroll_ + a->tree_scroll_ == 0);
	}
	a->bookmarks_shown_ = false;
	a->on_wheel(10, 300, -120);
	CHECK(a->kept_scroll_ == 1);
	a->lay_.fx.box = {0, 10, 40, 30};
	a->lay_.fy.track = {100, 10, 140, 30};
	a->on_wheel(10, 20, 120);
	a->on_wheel(110, 20, -120);
	CHECK(a->loss_x_ == 3 && a->loss_y_ == 3);
}

// The game on the board goes to the end of the list without its passes ("list addgame", and at the end of a game
// against the computer when it is set so); the games found by a search are not shown after "list clear" or the menu.
static void test_list_add_game()
{
	auto a = make_app();
	Position s;
	s.black = u64{1} << 0 | u64{1} << 56;  // a1 a8
	s.white = u64{1} << 1 | u64{1} << 57;  // b1 b8
	s.side = kBlack;
	a->game_.reset(s);
	CHECK(a->game_.play(parse_square("c1")) && a->game_.play(parse_square("c8")));  // (white passes between)
	CHECK(a->game_.size() == 3 && a->game_.moves()[1] == kPass && a->game_.now().game_over());
	std::wstring err;
	CHECK(a->script_command("list addgame", 1, &err) && a->list_.size() == 1 && a->list_index_ == 0);
	const auto mv = a->list_.moves(0);
	CHECK(a->list_.start(0) == s && mv.size() == 2 && mv[0] == parse_square("c1") && mv[1] == parse_square("c8"));
	a->play_mode_ = PlayMode::HumanBlack;
	a->end_keep_ = false;
	a->end_list_ = true;
	a->game_end_check();
	CHECK(a->game_end_done_ && a->list_.size() == 2 && a->list_.moves(1).size() == 2 && a->kept_.empty());
	a->play_mode_ = PlayMode::Free;
	a->hits_.push_back(ListHit{1, 2, 0});
	a->hits_shown_ = true;
	a->on_command(cmd::ListSearchClear);
	CHECK(a->hits_.empty() && !a->hits_shown_ && a->list_.size() == 2);
	a->hits_.push_back(ListHit{1, 2, 0});
	a->hits_shown_ = true;
	a->list_file_ = L"D:\\games.txt";  // (read or saved before: its name is over the list)
	CHECK(a->script_command("list clear", 1, &err) && a->list_.empty() && a->list_index_ == -1 && a->hits_.empty() && !a->hits_shown_);
	CHECK(a->list_file_.empty());  // as the menu
}

// An engine that does not read its input for a while: the lines sent wait in the pipe (up to a megabyte), and the
// window does not wait for the engine (200 KB here, the lines of some hundreds of positions).
static void test_send_not_read()
{
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	EngineProcess p;
	CHECK(p.start(self, L"--engine deaf", tmp, nullptr, 0, 0, nullptr));
	// more than the pipe holds, from the thread of the window: none of the sends waits for the engine
	const std::string line = std::string(999, 'x') + "\n";
	const ULONGLONG t0 = GetTickCount64();
	bool all = true;
	for (int i = 0; i < 3000; ++i) all = p.send(line) && all;
	CHECK(all && GetTickCount64() - t0 < 1000);
	// closed with its commands not read: at once
	const ULONGLONG t1 = GetTickCount64();
	p.close(0);
	CHECK(GetTickCount64() - t1 < 3000 && !p.running());
	CHECK(!p.send(line));  // (closed: the sender is told)
	// an engine that has ended: a send is said to fail (here when the engine has ended before its commands were written)
	CHECK(p.start(self, L"--engine deaf 0", tmp, nullptr, 0, 0, nullptr));
	for (const ULONGLONG end = GetTickCount64() + 5000; !p.exited() && GetTickCount64() < end;) Sleep(5);
	bool failed = false;
	for (const ULONGLONG end = GetTickCount64() + 5000; !failed && GetTickCount64() < end; Sleep(5)) failed = !p.send(line);
	CHECK(failed);
	p.close(0);
}

// An engine that ends with a last line not ended by '\n' (Edax without its eval file says so that way): the line is
// read, once.
static void test_last_line_unended()
{
	wchar_t tmp[MAX_PATH];
	GetTempPathW(MAX_PATH, tmp);
	EngineProcess p;
	CHECK(p.start(self, L"-q", tmp, nullptr, 0, 0, nullptr));
	for (const ULONGLONG end = GetTickCount64() + 5000; !p.exited() && GetTickCount64() < end;) Sleep(5);
	CHECK(p.exited());
	std::vector<std::string> lines;
	p.take_lines(lines);
	p.take_lines(lines);
	CHECK(lines.size() == 1 && lines[0] == "Cannot open the eval file");
	p.close(0);
	lines.clear();
	p.take_lines(lines);
	CHECK(lines.empty());
}

// config.ini that cannot be written (here a folder where it is written first): the log says the settings were not
// saved, and the file before stays.
static void test_config_not_saved()
{
	auto a = make_app();
	const std::wstring tmp = a->ini_path_ + L".tmp", failed = lang::f("config.save_failed", {a->ini_path_});
	DeleteFileW(a->ini_path_.c_str());
	a->level_ = 30;
	a->save_config();
	std::string text;
	CHECK(read_file(a->ini_path_, &text) && text.find("level=30") != std::string::npos && !logged(*a, failed));
	// every line with CRLF, the last one too
	CHECK(text.ends_with("\r\n") && std::count(text.begin(), text.end(), '\n') == static_cast<std::ptrdiff_t>(std::count(text.begin(), text.end(), '\r')));
	CHECK(!file_there(tmp));
	CreateDirectoryW(tmp.c_str(), nullptr);
	a->level_ = 31;
	a->save_config();
	CHECK(logged(*a, failed));
	CHECK(read_file(a->ini_path_, &text) && text.find("level=31") == std::string::npos && text.find("level=30") != std::string::npos);
	RemoveDirectoryW(tmp.c_str());
	a->log_.clear();
	a->save_config();  // (the settings are written the next time)
	CHECK(!logged(*a, failed) && read_file(a->ini_path_, &text) && text.find("level=31") != std::string::npos);
	DeleteFileW(a->ini_path_.c_str());
}

// A text format or a gradient that cannot be made (a size of 0, no stops) is null and not kept: drawing and measuring
// with it do nothing, and the gradient is made when it can be.
static void test_gfx_failed()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 200, 100, nullptr, nullptr, nullptr, nullptr);
	Gfx &gx = a->gfx_;
	CHECK(gx.init(a->hwnd_));
	gx.resize();
	CHECK(gx.text(0, false) == nullptr && gx.text(-3, true, Align::Center, Face::Number) == nullptr);
	CHECK(gx.text(12, false) != nullptr && gx.text(0, false) == nullptr);
	CHECK(gx.text_width(L"f5", nullptr) == 0);
	if (gx.begin_frame()) {
		gx.draw_text(L"f5", nullptr, rect_f(0, 0, 50, 20), D2D1::ColorF(0, 0, 0));
		gx.end_frame();
	}
	const GradientStop stops[2] = {{0, D2D1::ColorF(1, 0, 0)}, {1, D2D1::ColorF(0, 0, 1)}};
	CHECK(gx.gradient(999, stops, 0) == nullptr);
	CHECK(gx.gradient(999, stops, 2) != nullptr);
	// a shape without its outline (the font or the geometry could not be made: Gfx::shape) is drawn as nothing
	const NumberShape none{};
	if (gx.begin_frame()) {
		gx.fill_shape(none, gx.brush(D2D1::ColorF(0, 0, 0)));
		gx.stroke_shape(none, gx.brush(D2D1::ColorF(0, 0, 0)), 1.0f);
		gx.end_frame();
	}
	CHECK(!none.fill_real && !none.stroke_real);
	const NumberShape &s = gx.shape(L"-12", 20);
	CHECK(s.geom && s.bounds.right > s.bounds.left);
	DestroyWindow(a->hwnd_);
}

// The bookmarks are kept in kept.txt next to the exe, put in its place whole. When it cannot be written, the log says
// so and the file before stays; with no bookmarks it goes.
static void test_kept_file()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"ng-app-test-kept", file = dir + L"\\kept.txt", tmp = file + L".tmp";
	CreateDirectoryW(dir.c_str(), nullptr);
	DeleteFileW(file.c_str());
	a->exe_dir_ = dir;
	const std::wstring failed = lang::f("kept.save_failed", {file});
	a->game_.play(parse_square("f5"));
	a->keep_now(false);
	std::string text;
	CHECK(read_file(file, &text) && text.find("\tf5\t1\tasked") != std::string::npos);
	CHECK(GetFileAttributesW(tmp.c_str()) == INVALID_FILE_ATTRIBUTES && !logged(*a, failed));
	// a folder where the file is written first: it cannot be put in the place of kept.txt
	CreateDirectoryW(tmp.c_str(), nullptr);
	a->game_.play(parse_square("d6"));
	a->keep_now(false);
	CHECK(a->kept_.size() == 2 && logged(*a, failed));
	CHECK(read_file(file, &text) && text.find("f5d6") == std::string::npos && text.find("\tf5\t1\tasked") != std::string::npos);
	RemoveDirectoryW(tmp.c_str());
	a->log_.clear();
	for (int k = 0; k < 2; ++k) {
		a->kept_sel_ = 0;
		a->kept_command(cmd::KeptDelete);
	}
	CHECK(a->kept_.empty() && GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES && !logged(*a, failed));
	RemoveDirectoryW(dir.c_str());
}

// A board given as text ("board" of a script) starts a game there, the game before kept as a bookmark and the board
// said in the log; a text that is no board is refused.
static void test_board_text()
{
	auto a = make_app();
	a->game_.play(parse_square("f5"));
	Position s;
	s.black = u64{1} << 0 | u64{1} << 56;
	s.white = u64{1} << 1 | u64{1} << 57;
	s.side = kBlack;
	std::wstring err;
	CHECK(a->script_command("board " + s.to_board_string(), 1, &err));
	CHECK(a->game_.start() == s && a->game_.size() == 0 && a->kept_.size() == 1 && logged(*a, lang::t("status.pasted_board")));
	err.clear();
	CHECK(!a->script_command("board xyz", 1, &err) && err == lang::t("script.bad_board") && a->game_.start() == s);
	DeleteFileW((a->exe_dir_ + L"\\kept.txt").c_str());
}

// The design is switched with one key (D) or "design toggle".
static void test_design_toggle()
{
	auto a = make_app();
	std::wstring err;
	const Design d = a->design_;
	CHECK(a->script_command("design toggle", 1, &err) && a->design_ != d);
	CHECK(a->script_command("design toggle", 1, &err) && a->design_ == d);
}

// The settings of config.ini given by their names, in any case: each name is read and written again as it is, another
// name gives the default. The language is its code as it is. The script commands of these settings take the same names.
static void test_config_names()
{
	auto a = make_app();
	const struct {
		const char *section, *key;
		std::vector<const char *> names;
		int def;
		int (*value)(const App &);
	} settings[] = {
		{"view", "design", {"standard", "paw"}, 0, [](const App &x) { return static_cast<int>(x.design_); }},
		{"view", "effects", {"on", "subdued", "off"}, 0, [](const App &x) { return static_cast<int>(x.effects_); }},
		{"view", "top_effect", {"strong", "normal", "weak"}, 1, [](const App &x) { return static_cast<int>(x.top_effect_); }},
		{"view", "cell_info", {"none", "positions", "level", "stage", "umi"}, 0, [](const App &x) { return static_cast<int>(x.cell_info_); }},
		{"analysis", "umi", {"best", "loss", "off", "range"}, 0, [](const App &x) { return static_cast<int>(x.umi_); }},
		{"window", "tab", {"moves", "book", "record", "list", "tree"}, 0, [](const App &x) { return static_cast<int>(x.tab_); }},
		{"play", "opening", {"search", "best", "wide"}, 1, [](const App &x) { return static_cast<int>(x.opening_); }},
	};
	auto load = [&](const std::string &text) {
		FILE *f = nullptr;
		_wfopen_s(&f, a->ini_path_.c_str(), L"wb");
		CHECK(f != nullptr);
		if (f) {
			std::fputs(text.c_str(), f);
			std::fclose(f);
		}
		a->load_config();
	};
	for (const auto &s : settings) {
		const std::string head = std::string("[") + s.section + "]\r\n" + s.key + "=";
		for (int k = 0; k < static_cast<int>(s.names.size()); ++k) {
			std::string upper = s.names[k];
			for (char &c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			for (const std::string &name : {std::string(s.names[k]), upper}) {
				load(head + name + "\r\n");
				CHECK(s.value(*a) == k);
				a->save_config();
				CHECK(a->ini_.get(s.section, s.key) == s.names[k]);
			}
		}
		load(head + "other\r\n");
		CHECK(s.value(*a) == s.def);
		a->save_config();
		CHECK(a->ini_.get(s.section, s.key) == s.names[s.def]);
	}
	for (const char *code : {"ja", "en", "zh-Hans", "zh-Hant"}) {
		load(std::string("[view]\r\nlanguage=") + code + "\r\n");
		CHECK(a->lang_ == code);
	}
	load("[view]\r\nlanguage=EN\r\n");
	CHECK(a->lang_ == "ja");
	DeleteFileW(a->ini_path_.c_str());

	std::wstring err;
	const char *tabs[] = {"moves", "book", "record", "list", "tree"};
	for (int k : {1, 4, 2, 3, 0}) CHECK(a->script_command(std::string("tab ") + tabs[k], 1, &err) && a->tab_ == static_cast<Tab>(k));
	CHECK(a->script_command("tab TREE", 1, &err) && a->tab_ == Tab::Tree);
	const char *cells[] = {"none", "positions", "level", "stage", "umi"};
	for (int k : {3, 1, 4, 2, 0}) CHECK(a->script_command(std::string("cellinfo ") + cells[k], 1, &err) && a->cell_info_ == static_cast<CellInfo>(k));
	const char *effects[] = {"on", "subdued", "off"};
	for (int k : {2, 1, 0}) CHECK(a->script_command(std::string("effects ") + effects[k], 1, &err) && a->effects_ == static_cast<Effects>(k));
	const char *openings[] = {"search", "best", "wide"};
	for (int k : {2, 0, 1}) CHECK(a->script_command(std::string("opening ") + openings[k], 1, &err) && a->opening_ == static_cast<Opening>(k));
	CHECK(a->script_command("design paw", 1, &err) && a->design_ == Design::Paw);
	CHECK(a->script_command("design standard", 1, &err) && a->design_ == Design::Standard);
	for (const char *bad : {"tab other", "cellinfo other", "effects subdue", "opening other", "design other", "lang EN", "lang de"}) {
		err.clear();
		CHECK(!a->script_command(bad, 1, &err) && err == lang::t("script.bad_word"));
	}
	CHECK(a->script_command("lang ja", 1, &err) && a->lang_ == "ja");
}

// With a real engine (app_test --real <engine exe> <book>, not run by ctest): the position changed again and again, so
// that the book analyses asked are stopped before their end; once the engine is quiet, every number stopped has had
// the end of its answer (none kept taken for good), and only the requests of the position shown are left.
static int real_engine(const std::wstring &exe, const std::wstring &book)
{
	auto a = make_app();
	a->show_eval_ = a->use_book_ = a->count_ = true;
	a->tab_ = Tab::Book;
	const std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));
	EngineSlot &s = a->eng_[0];
	s.generation = 1;
	const std::wstring args = L"-q -eval-file \"" + dir + L"\\data\\eval.dat\" -n-tasks 1 -level 2 -book-file \"" + book + L"\"";
	s.alive = s.proc.start(exe, args, dir, a->hwnd_, WM_ENGINE, engine_tag(0, 1), nullptr);
	s.loaded = true;
	CHECK(s.alive);
	a->send(0, "mode 3\n");
	auto pump = [&](int ms) {
		const ULONGLONG end = GetTickCount64() + ms;
		while (GetTickCount64() < end) {
			MSG m{};
			while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
			Sleep(1);
		}
	};
	const char *line = "f5d6c3d3c4f4f6f3e6e7d7c5b6";
	size_t stopped_max = 0;
	for (int round = 0; round < 30; ++round) {
		a->game_ = Game{};
		for (int i = 0; line[i] && line[i + 1]; i += 2) {
			a->game_.play(parse_square(std::string(line + i, 2)));
			a->request_analysis();
			pump(round % 3 == 0 ? 0 : 5);
			stopped_max = std::max(stopped_max, a->stopped_.size());
		}
		a->base_ = round % 2 ? "deviate" : "deviate2";  // other settings: the points of the graph stopped too
	}
	a->request_analysis();  // (with the settings of now)
	// quiet: the answers of the position shown come to their end
	const ULONGLONG end = GetTickCount64() + 60000;
	while (GetTickCount64() < end && !(a->book_id_ == 0 && a->values_id_ == 0 && a->count_id_ == 0 && a->levels_id_ == 0 && a->best_id_ == 0 &&
	                                   a->graph_id_ == 0 && a->stopped_.empty()))
		pump(50);
	std::printf("stopped at most %zu at a time; now: stopped %zu, requests %zu (book %d graph %d missing %d)\n", stopped_max,
	            a->stopped_.size(), a->requests_.size(), a->book_id_, a->graph_id_, a->missing_id_);
	CHECK(stopped_max > 0);
	CHECK(a->stopped_.empty());
	for (const auto &[id, r] : a->requests_) CHECK(id == a->missing_id_);  // the list of missing lines may go on
	const PosInfo *info = a->cache_.peek(a->game_.now());
	CHECK(info && info->book_done && info->book_params == a->book_params());
	return failures ? 1 : 0;
}

// The light of the effects of each stage (app_test --glow <folder>, not run by ctest): the moves of a position get the
// stages 0 to 7; each square is drawn at many times with the effects on and off, and the light the effects add (the
// sum of the gains of brightness over the square, in pixels at full white) is written per stage, with its largest
// value and how much it moves from one time to the next. Pictures of the board go to the folder.
static bool render(App &a, std::vector<BYTE> &px, double t, bool board)
{
	Gfx &g = a.gfx_;
	ID2D1DeviceContext *dc = g.dc()->d;  // (Windows: the Direct2D device context of the canvas)
	const UINT w = g.width(), h = g.height();
	const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
	Microsoft::WRL::ComPtr<ID2D1Bitmap1> frame, read;
	if (FAILED(dc->CreateBitmap({w, h}, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf, 96, 96), &frame))) return false;
	Microsoft::WRL::ComPtr<ID2D1Image> old;
	dc->GetTarget(&old);
	dc->SetTarget(frame.Get());
	dc->BeginDraw();
	dc->SetTransform(Matrix::Identity());
	dc->Clear(theme(a.design_).bg);
	if (board) draw_board(a);
	for (int sq = 0; sq < 64; ++sq) draw_cell(a, sq, t);
	const HRESULT hr = dc->EndDraw();
	dc->SetTarget(old.Get());
	if (FAILED(hr)) return false;
	if (FAILED(dc->CreateBitmap({w, h}, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf, 96, 96), &read)))
		return false;
	const D2D1_POINT_2U at{0, 0};
	const RectU all{0, 0, w, h};
	if (FAILED(read->CopyFromBitmap(&at, frame.Get(), &all))) return false;
	D2D1_MAPPED_RECT mr{};
	if (FAILED(read->Map(D2D1_MAP_OPTIONS_READ, &mr))) return false;
	px.resize(static_cast<size_t>(w) * h * 4);
	for (UINT y = 0; y < h; ++y) std::memcpy(px.data() + static_cast<size_t>(y) * w * 4, mr.bits + static_cast<size_t>(y) * mr.pitch, w * 4);
	read->Unmap();
	return true;
}

static double brightness(const std::vector<BYTE> &px, UINT w, const RectF &r, const std::vector<BYTE> *base, double *gain)
{
	double sum = 0, g = 0;
	for (int y = static_cast<int>(r.top); y < static_cast<int>(r.bottom); ++y)
		for (int x = static_cast<int>(r.left); x < static_cast<int>(r.right); ++x) {
			const size_t i = (static_cast<size_t>(y) * w + x) * 4;
			auto lum = [&](const std::vector<BYTE> &p) { return (0.0722 * p[i] + 0.7152 * p[i + 1] + 0.2126 * p[i + 2]) / 255.0; };
			const double v = lum(px);
			sum += v;
			if (base) g += std::max(0.0, v - lum(*base));
		}
	if (gain) *gain = g;
	return sum;
}

static int glow_measure(const std::wstring &dir)
{
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 900, 900, nullptr, nullptr, nullptr, nullptr);
	if (!a->gfx_.init(a->hwnd_)) return 2;
	a->gfx_.resize();
	a->panel_hidden_ = true;
	a->show_eval_ = a->use_book_ = true;
	a->layout();
	// a position with many moves: the first eight get the stages 0 to 7, all with the same value
	for (const char *mv : {"f5", "d6", "c3", "d3", "c4", "f4", "f6", "f3", "e6", "e7"}) a->game_.play(parse_square(mv));
	PosInfo &info = a->cache_.get(a->game_.now());
	std::vector<int> sqs;
	for (auto &m : info.moves) {
		if (sqs.size() == 8) break;
		m.book_row = m.in_book = true;
		m.book_value = 4;
		m.book_level = 21;
		m.stage = static_cast<int>(sqs.size());
		sqs.push_back(m.sq);
	}
	if (sqs.size() < 8) return 3;
	const int frames = 120;  // 6 seconds
	std::printf("design top stage light peak motion\n");
	for (const Design d : {Design::Standard, Design::Paw})
		for (const TopEffect top : {TopEffect::Strong, TopEffect::Normal, TopEffect::Weak}) {
			a->design_ = d;
			a->top_effect_ = top;
			a->gfx_.clear_shapes();
			std::vector<BYTE> off, on, prev;
			a->effects_ = Effects::Off;
			if (!render(*a, off, 0, false)) return 4;
			a->effects_ = Effects::On;
			a->prepare_glows();
			double light[8] = {}, peak[8] = {}, motion[8] = {};
			for (int f = 0; f < frames; ++f) {
				const double t = 0.05 * f;
				if (!render(*a, on, t, false)) return 4;
				for (int k = 0; k < 8; ++k) {
					const RectF r = a->lay_.cell_rect(sqs[static_cast<size_t>(k)]);
					double g = 0;
					brightness(on, a->gfx_.width(), r, &off, &g);
					light[k] += g / frames;
					peak[k] = std::max(peak[k], g);
					if (!prev.empty()) {
						double mv = 0;
						brightness(on, a->gfx_.width(), r, &prev, &mv);
						motion[k] += mv / (frames - 1);
					}
				}
				prev = on;
			}
			for (int k = 3; k < 8; ++k) {
				if (k == 7 || top == TopEffect::Normal)
					std::printf("%s %s %d %.0f %.0f %.1f\n", d == Design::Paw ? "paw" : "standard",
					            top == TopEffect::Strong ? "strong" : top == TopEffect::Weak ? "weak" : "normal", k, light[k], peak[k], motion[k]);
			}
			// the squares of the stages 3 to 7 side by side, at a few times
			if (top == TopEffect::Normal) {
				for (const double t : {0.4, 1.3, 2.2}) {
					for (int k = 3; k < 8; ++k) {
						const RectF r = a->lay_.cell_rect(sqs[static_cast<size_t>(k)]);
						const std::wstring name = dir + L"\\cell-" + (d == Design::Paw ? L"paw" : L"std") + L"-" + std::to_wstring(k) + L"-" +
						                          std::to_wstring(static_cast<int>(t * 10)) + L".png";
						a->gfx_.save_png(name, {static_cast<UINT32>(r.left), static_cast<UINT32>(r.top), static_cast<UINT32>(r.right), static_cast<UINT32>(r.bottom)}, [&] {
							a->gfx_.dc()->clear(theme(a->design_).bg);
							draw_board(*a);
							for (int sq = 0; sq < 64; ++sq) draw_cell(*a, sq, t);
						});
					}
				}
			}
			// pictures of the board at two times
			if (top == TopEffect::Normal || top == TopEffect::Strong) {
				for (const double t : {0.4, 1.3}) {
					const std::wstring name = dir + L"\\glow-" + (d == Design::Paw ? L"paw" : L"std") + L"-" +
					                          (top == TopEffect::Strong ? L"strong" : L"normal") + L"-" + std::to_wstring(static_cast<int>(t * 10)) + L".png";
					a->gfx_.save_png(name, {0, 0, a->gfx_.width(), a->gfx_.height()}, [&] {
						a->gfx_.dc()->clear(theme(a->design_).bg);
						draw_board(*a);
						for (int sq = 0; sq < 64; ++sq) draw_cell(*a, sq, t);
					});
				}
			}
		}
	return 0;
}

// The lines an engine wrote (app_test --replay <log>, not run by ctest), given again to the app through the engine
// of the tests: every book analysis of the log comes to its end however its lines were cut.
static int replay(const std::wstring &file)
{
	FILE *f = nullptr;
	if (_wfopen_s(&f, file.c_str(), L"rb") || !f) return 2;
	std::string text, line;
	for (int c; (c = std::fgetc(f)) != EOF;) text += static_cast<char>(c);
	std::fclose(f);
	auto a = make_app();
	start_engine(*a);
	const PosKey key = key_of(a->game_.now());
	std::string out;
	int ends = 0;
	for (size_t i = 0, e; i < text.size(); i = e + 1) {
		e = text.find('\n', i);
		if (e == std::string::npos) e = text.size();
		line = text.substr(i, e - i);
		if (!line.empty() && line.back() == '\r') line.pop_back();
		for (size_t k = 0; (k = line.find("@begin id=", k)) != std::string::npos; ++k) {
			const int id = std::atoi(line.c_str() + k + 10);
			a->requests_[id] = {Request::Book, key};
			++ends;
		}
		out += "!" + line + "\n";
	}
	feed(*a, out);
	std::printf("analyses %d: %zu left without their end\n", ends, a->requests_.size());
	CHECK(a->requests_.empty());
	return failures ? 1 : 0;
}

// A file a job writes whole (book export, book extract, the base commands) takes the place of the file chosen only
// when the job has ended well: the file stays as it was while the job runs, when the job is not started, is stopped
// or says an error. A WThor file comes back with the players of its folder.
static void test_replace_after_job()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"ng-replace-test";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	CreateDirectoryW(dir.c_str(), nullptr);
	const std::wstring out = dir + L"\\out.txt";
	std::string text;
	auto job = [&](const std::wstring &file, bool well, bool error, const char *written, bool book_text = false) {
		CHECK(a->engine_path_or_say(file, App::FileUse::Replace, 2).has_value());
		CHECK(!a->moves_after_job_.empty());
		if (a->moves_after_job_.empty()) return;
		a->moves_after_job_.back().book_text = book_text;
		if (written) CHECK(write_file(a->moves_after_job_.back().from, written));
		CHECK(read_file(file, &text) && text == "old");  // (not taken away before the job ends)
		if (error) a->job_error(2);
		a->finish_moves(2, well);
		CHECK(a->moves_after_job_.empty());
	};
	CHECK(write_file(out, "old"));
	job(out, false, false, "new");  // stopped
	CHECK(read_file(out, &text) && text == "old" && logged(*a, lang::f("log.file_not_replaced", {out})));
	job(out, true, true, "new");  // an error said
	CHECK(read_file(out, &text) && text == "old");
	job(out, true, false, nullptr);  // not started (or nothing written)
	CHECK(read_file(out, &text) && text == "old");
	job(out, true, false, "incomplete\n% depth 10", true);
	CHECK(read_file(out, &text) && text == "old");
	job(out, true, false, "complete\n% depth 10\r\n", true);
	CHECK(read_file(out, &text) && text == "complete\n% depth 10\r\n");
	CHECK(write_file(out, "old"));
	job(out, true, false, "new");
	CHECK(read_file(out, &text) && text == "new" && logged(*a, lang::f("log.file_moved", {out, L""}).substr(0, 8)));

	// 出力先を開いたままにして移動を失敗させる。
	const auto part = out + L".part" + std::to_wstring(process_id());
	CHECK(write_file(part, "user") && write_file(out, "old"));
	HANDLE held = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(held != INVALID_HANDLE_VALUE);
	job(out, true, false, "new");
	CloseHandle(held);
	CHECK(read_file(part, &text) && text == "user");
	CHECK(read_file(out, &text) && text == "old");

	// コピー元の移動だけを拒み、同じドライブでコピーを試す。
	CHECK(SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_READONLY));
	CHECK(make_dir(part + L"-1"));
	CHECK(a->engine_path_or_say(out, App::FileUse::Replace, 2).has_value());
	if (!a->moves_after_job_.empty()) {
		const auto from = a->moves_after_job_.back().from;
		CHECK(write_file(from, "copied"));
		HANDLE src = CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		CHECK(src != INVALID_HANDLE_VALUE);
		CHECK(a->finish_moves(2, true) && read_file(out, &text) && text == "copied");
		CloseHandle(src);
		CHECK(read_file(part, &text) && text == "user" && dir_exists(part + L"-1"));
	}
	CHECK(SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL));

	const std::wstring wtb = dir + L"\\out.wtb", players = dir + L"\\WTHOR.JOU";
	const auto lock = players + L".lock";
	CHECK(write_file(lock, "user"));
	CHECK(write_file(wtb, "old") && write_file(players, "p1"));
	CHECK(a->engine_path_or_say(wtb, App::FileUse::Replace, 2).has_value() && !a->moves_after_job_.empty());
	if (!a->moves_after_job_.empty()) {
		const App::PendingMove &m = a->moves_after_job_.back();
		CHECK(read_file(m.also_from, &text) && text == "p1" && m.also_to == players);
		FileLock other;
		CHECK(!other.lock(lock, true, true));
		CHECK(write_file(m.also_from, "p2") && write_file(m.from, "games"));
		a->finish_moves(2, true);
		CHECK(read_file(wtb, &text) && text == "games" && read_file(players, &text) && text == "p2");
		CHECK(read_file(lock, &text) && text == "user");
		CHECK(other.lock(lock, true, true));
		other.close();
		CHECK(read_file(lock, &text) && text == "user");
	}
	std::filesystem::remove_all(dir, ec);
}

// The lines of the book tree are kept between drawings: drawn again (a scroll, the mouse) they are not made again, and
// they are the same as lines made anew (the order, the rows a click goes to, the values) after each change: the
// scroll, a value of the cache, a node closed.
static void test_tree_kept()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1200, 800, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->use_book_ = true;
	a->eng_[0].alive = true;  // (no process: the tree is drawn from the cache)
	a->tab_ = Tab::Tree;
	a->tree_set_ = true;
	a->lay_.table = {0, 100, 400, 100 + 4 * a->lay_.row};  // three rows under the head
	const Position root;
	const int f5 = parse_square("f5"), d3 = parse_square("d3");
	auto in_book = [&](const Position &p) {
		PosInfo &info = a->cache_.get(p);
		info.values_done = info.book_done = true;
		int v = 0;
		for (auto &m : info.moves) {
			m.in_book = m.book_row = true;
			m.book_value = v += 2;
		}
	};
	in_book(root);
	in_book(root.play(f5));
	a->tree_open_ = {{f5}};
	struct Seen {
		std::vector<std::vector<int>> rows;
		std::vector<std::tuple<int, int, int, bool>> lines;  // depth, square, value, open
		bool operator==(const Seen &) const = default;
	};
	auto draw = [&] {
		ID2D1DeviceContext *dc = a->gfx_.dc()->d;
		dc->BeginDraw();
		draw_panel(*a);
		dc->EndDraw();
		Seen s;
		for (const auto &r : a->tree_rows_) s.rows.push_back(r.path);
		for (const auto &l : a->tree_lines_) s.lines.emplace_back(l.depth, l.m ? l.m->sq : -1, l.m ? l.m->book_value : 0, l.open);
		return s;
	};
	auto fresh = [&] {
		a->tree_lines_root_.reset();
		return draw();
	};
	const Seen first = draw();
	CHECK(first.rows.size() >= 3 && first.lines.size() == 7);  // (4 moves, 3 under f5)
	const std::uint64_t made = a->tree_lines_generation_;
	CHECK(draw() == first && a->tree_lines_generation_ == made && a->cache_.generation() == made);
	CHECK(fresh() == first);
	a->tree_scroll_ = 2;
	const Seen scrolled = draw();
	CHECK(scrolled.rows.size() >= 3 && scrolled.rows[0] == first.rows[2] && a->tree_lines_generation_ == a->cache_.generation());
	CHECK(fresh() == scrolled);
	a->tree_scroll_ = 0;
	a->cache_.get(root).find(d3)->book_value = 99;  // the best move now
	const Seen changed = draw();
	CHECK(changed.rows[0] == std::vector<int>{d3} && fresh() == changed);
	a->tree_open_.clear();
	const Seen closed = draw();
	CHECK(closed.lines.size() == 4 && fresh() == closed);
	a->eng_[0].alive = false;
}

// The next position of the tree to ask for is the first open node seen (every node above it open) whose answer has not
// come, in the order of the nodes: the same as looked for node by node from the root.
static void test_tree_next()
{
	auto a = make_app();
	a->use_book_ = true;
	a->tree_set_ = true;
	std::mt19937 r(7);
	std::vector<std::vector<int>> nodes{{}};
	a->tree_open_ = {{std::vector<int>{}}};
	while (nodes.size() < 150) {
		std::vector<int> path = nodes[r() % nodes.size()];
		const Position p = a->tree_position(path);
		u64 m = p.moves();
		if (!m || path.size() > 12) continue;
		for (int k = static_cast<int>(r() % std::popcount(m)); k > 0; --k) m &= m - 1;
		path.push_back(std::countr_zero(m));
		if (a->tree_open_.insert(path).second) nodes.push_back(path);
	}
	for (int k = 0; k < 20; ++k) a->tree_open_.erase(nodes[1 + r() % (nodes.size() - 1)]);  // (nodes left open under closed ones)
	a->tree_open_.insert({parse_square("f5"), parse_square("a1"), parse_square("f6")});     // (moves that cannot be played)
	a->tree_open_.insert({parse_square("f5"), parse_square("a1")});
	a->tree_open_.insert({parse_square("f5")});
	auto expected = [&](bool values) -> std::optional<Position> {
		for (const auto &path : a->tree_open_) {
			if (!a->tree_visible(path)) continue;
			const Position p = a->tree_position(path);
			if (p.game_over()) continue;
			const PosInfo *info = std::as_const(a->cache_).peek(p);
			if (!info || (values ? !info->values_done : !info->book_done)) return p;
		}
		return std::nullopt;
	};
	int asked = 0;
	for (std::optional<Position> p; (p = expected(true)); ++asked) {
		CHECK(a->tree_next_wanted(true) == p);
		PosInfo &info = a->cache_.get(*p);
		info.set_book_params(a->book_params());
		info.values_done = true;
		if (asked % 3) info.book_done = true;
		CHECK(a->tree_next_wanted(false) == expected(false));
	}
	CHECK(asked > 50 && !a->tree_next_wanted(true));
}

// The engines without the book get an empty book (the start position alone), which they read at once: one not there they
// make, with a search of the start position at their level.
static void test_empty_book()
{
	auto a = make_app();
	const std::wstring file = path_join(a->temp_dir_, L"nobook-test.dat");
	delete_file(file);
	CHECK(a->nobook_args(L"nobook-test.dat", false) && !path_exists(file));  // (left to the engine)
	const auto args = a->nobook_args(L"nobook-test.dat");
	CHECK(args == a->nobook_args(L"nobook-test.dat", false));  // (the same options)
	CHECK(file_size(file) == 84);
	BookFile book;
	CHECK(book.open(file));
	const auto start = book.find(Position{});
	CHECK(start && start->leaf != kNoMove && !book.find(Position{}.play(parse_square("f5"))));
	book.close();
	CHECK(write_file(file, "kept") && a->nobook_args(L"nobook-test.dat") && file_size(file) == 4);  // (one there stays)
	delete_file(file);
}

// A script that waits for the analysis goes on when the last answer has come, not only when its timer looks; an answer
// still to come (here the count of the positions) leaves it to the timer.
static void test_script_goes_on()
{
	auto a = make_app();
	a->show_eval_ = a->use_book_ = a->count_ = true;
	start_engine(*a);
	std::wstring err;
	CHECK(a->script_command("wait 60", 1, &err));
	a->kill_timer(kTimerScript);
	a->position_changed();
	answer_values(*a);
	CHECK(a->book_id_ && a->count_id_);
	feed(*a, "!@end id=" + std::to_string(a->book_id_) + " ms=0\n");
	pump_app(*a);
	CHECK(a->count_id_ && a->script_wait_ == App::ScriptWait::Analysis && !a->script_waiting());  // (what the timer looks at has come)
	feed(*a, "!@end id=" + std::to_string(a->count_id_) + " ms=0\n");
	pump_app(*a);
	CHECK(a->script_wait_ == App::ScriptWait::None);
}

// Engines that do not end by themselves are waited for together: 2 seconds, not 2 seconds each.
// a file the engine writes over is never given whole in its short (8.3) form: it would stay under that name
static void test_rewritten_file_keeps_its_name()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"\\ng dir sp", file = dir + L"\\g c.txt", plain = dir + L"\\gc.txt";
	make_dir(dir);
	CHECK(write_file(file, "f5d6\n") && write_file(plain, "f5d6\n"));
	const auto read = a->engine_path_or_say(file, App::FileUse::Read, 2);
	CHECK(read && a->moves_after_job_.empty());
	// the name with a space goes through the temporary folder and comes back under its own name
	const auto p = a->engine_path_or_say(file, App::FileUse::Rewrite, 2);
	CHECK(p && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == file && p->find(' ') == std::string::npos);
	std::string there;
	CHECK(p && read_file(widen(*p), &there) && there == "f5d6\n");
	CHECK(p && write_file(widen(*p), "f5d6c3\n"));
	a->finish_moves(2, true);
	CHECK(a->moves_after_job_.empty() && read_file(file, &there) && there == "f5d6c3\n");
	// a plain name is written in its place where the drive keeps short names (the folder in its short form), else as above
	const auto q = a->engine_path_or_say(plain, App::FileUse::Rewrite, 2);
	CHECK(q && (a->moves_after_job_.empty() ? q->ends_with("\\gc.txt") : a->moves_after_job_[0].to == plain));
	a->finish_moves(2, true);
	CHECK(file_exists(plain));
	delete_file(file);
	delete_file(plain);
	RemoveDirectoryW(dir.c_str());
}

static void test_engines_end_together()
{
	auto a = make_app();
	for (int role = 1; role < 5; ++role) CHECK(a->eng_[role].proc.start(self, L"--engine deaf", a->temp_dir_, nullptr, 0, 0, nullptr));
	const ULONGLONG t0 = GetTickCount64();
	bool ended = false;
	a->stop_engines([&] { ended = true; });
	const ULONGLONG ms = GetTickCount64() - t0;
	CHECK(ended && ms >= 1500 && ms < 5000);
	for (const EngineSlot &s : a->eng_) CHECK(!s.proc.running());
}

// A drawing asked before the last frame has gone to the screen does not hold the window: it is done after it (WM_FRAME).
static void test_frame_waits()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 600, 400, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->paint();
	CHECK(!a->frame_waits_);  // (the first frame is drawn at once)
	for (int k = 0; k < 100 && !a->frame_waits_; ++k) a->paint();
	CHECK(a->frame_waits_);
	const ULONGLONG t0 = GetTickCount64();
	for (int k = 0; k < 100; ++k) a->paint();
	CHECK(GetTickCount64() - t0 < 500);  // (100 frames shown one after the other take 1.6 seconds at 60 a second)
	bool ready = false;
	for (const ULONGLONG end = GetTickCount64() + 3000; !ready && GetTickCount64() < end; Sleep(1)) {
		pump_app(*a);
		ready = a->gfx_.frame_ready(WM_FRAME);
	}
	CHECK(ready);
	a->paint();
	CHECK(!a->frame_waits_);
	// a change of the size: drawn at once
	SetWindowPos(a->hwnd_, nullptr, 0, 0, 640, 420, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	a->gfx_.resize();
	a->layout();
	a->paint();
	CHECK(!a->frame_waits_);
	// the same text has the same width when it is found again, also after the fonts were made again
	Gfx &gx = a->gfx_;
	const float w = gx.text_width(L"f5d6", gx.text(14, false));
	CHECK(w > 0 && gx.text_width(L"f5d6", gx.text(14, false)) == w && gx.text_width(L"f5d6", gx.text(28, false)) > w);
	gx.clear_fonts();
	CHECK(gx.text_width(L"f5d6", gx.text(14, false)) == w);
	DestroyWindow(a->hwnd_);
}

// The progress of a learning is drawn in the log row alone, and the lines that come while it waits for the screen are read
// after it: the last one is shown, and the end of the learning is not missed.
static void test_learning_progress()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 600, 400, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->paint();
	start_engine(*a);
	a->learning_ = true;
	a->learn_cmd_ = "book correct";
	a->learn_end_id_ = 77;
	int sent = 0;
	const ULONGLONG end = GetTickCount64() + 10000;
	// the lines alone, without the messages of the screen
	while (!a->lines_wait_ && GetTickCount64() < end) {
		a->eng_[0].proc.send("!Correcting solved positions..." + std::to_string(++sent) + "\n");
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->lines_wait_ && a->log_frame_waits_ && !a->frame_waits_);
	a->eng_[0].proc.send("!Correcting solved positions...the last\n");
	auto pump = [&] {
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
		pump_app(*a);
	};
	while (a->learn_progress_.find(L"the last") == std::wstring::npos && GetTickCount64() < end) pump();
	CHECK(a->learn_progress_.find(L"the last") != std::wstring::npos && a->learning_);
	a->eng_[0].proc.send("!echo: \"M77\" is not on or off; ignored\n");
	while (a->learning_ && GetTickCount64() < end) pump();
	CHECK(!a->learning_);
	a->eng_[0].proc.close(0);
	DestroyWindow(a->hwnd_);
}

// The record tab in a small window: the wheel brings the rows of the last moves into the rows drawn, and back to the
// first move (the rows drawn are those that a click goes to).
static void test_record_scroll()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1200, 800, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	for (bool moved = true; moved;) {  // a whole game: the first legal square each time
		moved = false;
		for (int sq = 0; sq < 64 && !moved; ++sq) moved = a->game_.play(sq);
	}
	CHECK(a->game_.size() >= 58);
	a->tab_ = Tab::Record;
	a->lay_.table = {0, 100, 300, 100 + 3 * a->lay_.row};
	auto draw = [&] {
		ID2D1DeviceContext *dc = a->gfx_.dc()->d;
		dc->BeginDraw();
		draw_panel(*a);
		dc->EndDraw();
		int first = 1 << 20, last = 0;
		for (const auto &[n, r] : a->record_rects_) {
			first = std::min(first, n);
			last = std::max(last, n);
			CHECK(r.top >= a->lay_.table.top && r.bottom <= a->lay_.table.bottom);
		}
		return std::pair{first, last};
	};
	const auto start = draw();
	CHECK(start.first == 1 && start.second < a->game_.size());
	for (int k = 0; k < 40; ++k) {
		a->on_wheel(10, 110, -120);
		draw();
	}
	CHECK(draw().second == a->game_.size());
	for (int k = 0; k < 40; ++k) {
		a->on_wheel(10, 110, 120);
		draw();
	}
	CHECK(draw().first == 1);
}

// "Next" and "Previous" through the games found go to the game found after or before the game shown (the first
// one when the game shown is not among them), and stay at the ends.
static void test_hits_next_prev()
{
	auto a = make_app();
	const std::uint8_t mv[] = {static_cast<std::uint8_t>(parse_square("f5")), static_cast<std::uint8_t>(parse_square("d6"))};
	for (int i = 0; i < 6; ++i) a->list_.add(Position{}, mv);
	a->hits_ = {ListHit{1, 1, 0}, ListHit{3, 1, 0}, ListHit{4, 1, 0}};
	a->hits_shown_ = true;
	a->list_index_ = 2;  // (not a game found)
	const struct {
		int cmd, want;
	} steps[] = {{cmd::ListNext, 1}, {cmd::ListNext, 3}, {cmd::ListNext, 4}, {cmd::ListNext, 4},
	             {cmd::ListPrev, 3}, {cmd::ListPrev, 1}, {cmd::ListPrev, 1}};
	for (const auto &s : steps) {
		a->list_command(s.cmd);
		CHECK(a->list_index_ == s.want);
	}
	a->list_index_ = 2;
	a->list_command(cmd::ListPrev);
	CHECK(a->list_index_ == 1);
}

// "tool base convert in.txt \"my out.txt\"" of a script: the second file is rewritten even when the first file is not
// quoted (so it goes through the temporary folder when its name has a space, rather than being passed in 8.3 form).
static void test_script_convert_out()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring dir = a->temp_dir_ + L"\\ng conv sp";
	const std::wstring in = dir + L"\\in.txt", spaced_in = dir + L"\\my in.txt", out = dir + L"\\my out.txt";
	make_dir(dir);
	CHECK(write_file(in, "f5d6\n") && write_file(spaced_in, "f5d6\n") && write_file(out, "e6f4\n"));
	a->script_dir_ = dir;
	std::wstring err;
	std::string copy;
	// first file unquoted, second file quoted: second file is FileUse::Rewrite
	CHECK(a->script_command("tool base convert in.txt \"my out.txt\"", 1, &err));
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == out);
	if (!a->moves_after_job_.empty()) CHECK(read_file(a->moves_after_job_[0].from, &copy) && copy == "e6f4\n");
	a->stop_tool();
	CHECK(a->moves_after_job_.empty());
	// both quoted: first is Read (not queued to move), second is Rewrite
	CHECK(a->script_command("tool base convert \"my in.txt\" \"my out.txt\"", 1, &err));
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == out);
	a->stop_tool();
	// only first quoted: first is Read (not queued to move)
	CHECK(a->script_command("tool base convert \"my in.txt\" out2.txt", 1, &err));
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
	a->stop_tool();
	delete_file(in);
	delete_file(spaced_in);
	delete_file(out);
	RemoveDirectoryW(dir.c_str());
}

// A bookmark thumbnail partly clipped by the right edge of the bookmark strip is not cached: widening the strip later
// draws the whole thumbnail instead of reusing a picture with the old background baked into its right edge.
static void test_bookmark_clip_cache()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 800, 600, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->kept_.clear();
	a->keep_now(true);
	a->bookmarks_shown_ = true;
	a->lay_.scale = 1.0f;
	a->lay_.tabs = a->lay_.range = a->lay_.table = a->lay_.splitter = a->lay_.record = a->lay_.graph = {};
	// pad=3, size=60 -> thumbnail r = [103, 103, 163, 163], clipped at B.right=160 while inside width_=800
	a->lay_.bookmarks = {100.0f, 100.0f, 160.0f, 166.0f};
	ID2D1DeviceContext *dc = a->gfx_.dc()->d;
	const Theme &th = theme(a->design_);
	dc->BeginDraw();
	dc->Clear(th.bg);
	draw_panel(*a);
	CHECK(SUCCEEDED(dc->EndDraw()));
	// widen the bookmark strip without changing r's position or size
	a->lay_.bookmarks.right = 200.0f;
	dc->BeginDraw();
	dc->Clear(th.bg);
	draw_panel(*a);
	CHECK(SUCCEEDED(dc->EndDraw()));
	ComPtr<ID2D1Image> target;
	ComPtr<ID2D1Bitmap1> frame, read;
	dc->GetTarget(&target);
	CHECK(target && SUCCEEDED(target.As(&frame)));
	if (frame) {
		const D2D1_RECT_U crop{161, 104, 162, 162};  // inside r, was outside B.right=160 on the first draw
		const D2D1_SIZE_U size{crop.right - crop.left, crop.bottom - crop.top};
		const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
			D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, frame->GetPixelFormat(), 96, 96);
		CHECK(SUCCEEDED(dc->CreateBitmap(size, nullptr, 0, bp, &read)));
		const D2D1_POINT_2U origin{0, 0};
		CHECK(read && SUCCEEDED(read->CopyFromBitmap(&origin, frame.Get(), &crop)));
		D2D1_MAPPED_RECT mr{};
		if (read && SUCCEEDED(read->Map(D2D1_MAP_OPTIONS_READ, &mr))) {
			const int bg_b = static_cast<int>(std::lround(th.bg.b * 255.0f));
			const int bg_g = static_cast<int>(std::lround(th.bg.g * 255.0f));
			const int bg_r = static_cast<int>(std::lround(th.bg.r * 255.0f));
			int non_bg = 0;
			for (UINT y = 0; y < size.height; ++y) {
				const BYTE *px = mr.bits + static_cast<size_t>(y) * mr.pitch;
				if (std::abs(static_cast<int>(px[0]) - bg_b) > 8 || std::abs(static_cast<int>(px[1]) - bg_g) > 8 ||
				    std::abs(static_cast<int>(px[2]) - bg_r) > 8)
					++non_bg;
			}
			CHECK(non_bg > static_cast<int>(size.height) / 2);
			read->Unmap();
		}
	}
	DestroyWindow(a->hwnd_);
}

// stop_engines does not send "quit" to a main engine that is learning before waiting on the other engines, and
// close_main_engine ends it at once instead of letting it start saving its book only to be killed.
static void test_stop_engines_while_learning()
{
	const std::wstring saved = make_app()->temp_dir_ + L"ng-learn-stop-saved.txt";
	DeleteFileW(saved.c_str());
	auto a = make_app();
	start_engine(*a, (L"--engine slowquit 200 \"" + saved + L"\"").c_str());
	a->eng_[0].book_changed = true;
	a->learning_ = true;
	CHECK(a->eng_[1].proc.start(self, L"--engine deaf 600", a->temp_dir_, nullptr, 0, 0, nullptr));
	a->stop_engines();
	CHECK(!a->eng_[0].proc.running() && !a->eng_[1].proc.running() && !a->learning_);
	CHECK(!file_there(saved));
	DeleteFileW(saved.c_str());
}

// The tool engine gets the pre-built empty book when its command is not a book command, even if a file path in the
// arguments holds "book"; a "book" or "b" command (in any case, on any line) lets the engine make its own.
static void test_tool_nobook_path()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring nb = path_join(a->temp_dir_, L"nobook-tool.dat");
	delete_file(nb);
	for (const char *cmd : {"solve D:\\mybook\\games.obf", "base convert D:\\notebook\\a.txt D:\\book\\b.txt", "bench 10"}) {
		CHECK(a->start_tool(cmd, L"t"));
		CHECK(file_exists(nb) && file_size(nb) == 84);
		a->stop_tool();
	}
	for (const char *cmd : {"book info", "b info", "mode 3\nBOOK info"}) {
		CHECK(a->start_tool(cmd, L"t"));
		CHECK(!file_exists(nb));
		a->stop_tool();
	}
}

// When frame_came reads waiting learning lines and on_engine paints the log row, frame_came does not call frame_ready
// a second time (which would arm an extra WM_FRAME wait).
static void test_frame_came_no_extra_wait()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 600, 400, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->paint();
	start_engine(*a);
	a->learning_ = true;
	a->learn_cmd_ = "book correct";
	a->learn_end_id_ = 78;
	int sent = 0;
	const ULONGLONG end = GetTickCount64() + 10000;
	while (!a->lines_wait_ && GetTickCount64() < end) {
		a->eng_[0].proc.send("!Correcting solved positions..." + std::to_string(++sent) + "\n");
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->lines_wait_ && a->log_frame_waits_);
	// wait for the pending WM_FRAME, then run frame_came once
	MSG fm{};
	bool got_frame = false;
	for (const ULONGLONG wait_end = GetTickCount64() + 3000; !got_frame && GetTickCount64() < wait_end; Sleep(1))
		got_frame = PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_REMOVE) != 0;
	CHECK(got_frame);
	while (PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_REMOVE)) {}
	a->frame_came();
	CHECK(!a->lines_wait_ && !a->log_frame_waits_);
	// no extra WM_FRAME wait was armed after paint_log already drew
	Sleep(120);
	CHECK(!PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_NOREMOVE));
	// if waiting lines bring no progress update, the previously held progress is still drawn
	a->lines_wait_ = true;
	a->log_frame_waits_ = true;
	a->frame_came();
	CHECK(!a->lines_wait_ && !a->log_frame_waits_);
	a->eng_[0].proc.close(0);
	DestroyWindow(a->hwnd_);
}

// Temporary copies and moves_after_job_ entries prepared before a job starts are cancelled (only their own) when a
// dialog is cancelled, a script command fails mid-way, or the job fails to start; they never overwrite a file when a
// later job finishes and never disturb a job already running.
static void test_aborted_job_files()
{
	auto a = make_app();
	auto set_tool_exe = [&](const std::wstring &exe) {
		for (const char *sec : {"nikque", "newedax"}) {
			a->ini_.set(sec, "dir", narrow(a->temp_dir_));
			a->ini_.set(sec, "exe", narrow(exe));
			a->ini_.set(sec, "eval", narrow(self));
		}
	};
	set_tool_exe(self);
	const std::wstring dir = a->temp_dir_ + L"\\ng abort sp";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring games = dir + L"\\my games.txt";
	const std::wstring other = dir + L"\\other games.txt";
	const std::wstring book = dir + L"\\my book.dat";
	const std::wstring exp = dir + L"\\book export.txt";
	auto count_temp = [&](const wchar_t *prefix) {
		int n = 0;
		for (const auto &e : std::filesystem::directory_iterator(a->temp_dir_, ec)) {
			const std::wstring name = e.path().filename().wstring();
			if (name.starts_with(prefix) && name != L"ng abort sp") ++n;
		}
		return n;
	};
	std::string text;

	// 1) BaseComplete cancelled at the rewrite confirmation dialog
	CHECK(write_file(games, "old1\n"));
	a->pick_open_hook_ = [&](const std::wstring &) { return games; };
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDCANCEL; };
	const int temp_before_1 = count_temp(L"f");
	a->base_command(cmd::BaseComplete);
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_1);
	CHECK(write_file(games, "new1\n"));
	CHECK(a->start_tool("bench 1", L"bench"));
	a->tool_ended(false);
	CHECK(read_file(games, &text) && text == "new1\n");

	// 2) BaseCorrect cancelled at empties dialog, at rewrite confirmation dialog, and when start_tool fails
	CHECK(write_file(games, "old2\n"));
	a->number_hook_ = [&](const std::wstring &) -> std::optional<int> { return std::nullopt; };
	a->base_command(cmd::BaseCorrect);
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_1);
	CHECK(write_file(games, "new2\n"));
	CHECK(a->start_tool("bench 1", L"bench"));
	a->tool_ended(false);
	CHECK(read_file(games, &text) && text == "new2\n");

	CHECK(write_file(games, "old3\n"));
	a->number_hook_ = [&](const std::wstring &) -> std::optional<int> { return 24; };
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDCANCEL; };
	a->base_command(cmd::BaseCorrect);
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_1);
	CHECK(write_file(games, "new3\n"));
	CHECK(a->start_tool("bench 1", L"bench"));
	a->tool_ended(false);
	CHECK(read_file(games, &text) && text == "new3\n");

	CHECK(write_file(games, "old4\n"));
	set_tool_exe(dir + L"\\missing-tool.exe");
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	a->base_command(cmd::BaseCorrect);
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_1);
	set_tool_exe(self);
	CHECK(write_file(games, "new4\n"));
	CHECK(a->start_tool("bench 1", L"bench"));
	a->tool_ended(false);
	CHECK(read_file(games, &text) && text == "new4\n");

	// 3) While another tool job is running, a failed BaseComplete cancels only its own staged files
	CHECK(write_file(other, "other_old\n") && write_file(games, "games_old\n"));
	a->script_dir_ = dir;
	std::wstring err;
	CHECK(a->script_command("tool base correct \"other games.txt\" 24", 1, &err));
	CHECK(a->tool_busy_ && a->tool_end_id_ > 0 && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == other &&
	      a->moves_after_job_[0].job == a->tool_end_id_);
	const std::wstring running_tmp = a->moves_after_job_.empty() ? std::wstring() : a->moves_after_job_[0].from;
	const int temp_while_running = count_temp(L"f");
	a->pick_open_hook_ = [&](const std::wstring &) { return games; };
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	a->base_command(cmd::BaseComplete);  // start_tool fails: tool_busy_
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == other);
	CHECK(count_temp(L"f") == temp_while_running);
	CHECK(!running_tmp.empty() && write_file(running_tmp, "other_new\n"));
	CHECK(write_file(games, "games_keep\n"));
	a->tool_ended(false);
	CHECK(a->moves_after_job_.empty());
	CHECK(read_file(other, &text) && text == "other_new\n");
	CHECK(read_file(games, &text) && text == "games_keep\n");

	// 3b) Failed start_tool on a .wtb file also cleans up its temporary subfolder and WTHOR.JOU copy
	const std::wstring wtb = dir + L"\\my wthor.wtb", players = dir + L"\\WTHOR.JOU";
	CHECK(write_file(wtb, "w_old") && write_file(players, "p_old"));
	set_tool_exe(dir + L"\\missing-tool.exe");
	const int temp_before_wtb = count_temp(L"f");
	a->pick_open_hook_ = [&](const std::wstring &) { return wtb; };
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	a->base_command(cmd::BaseComplete);
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_wtb);
	set_tool_exe(self);

	// 4) Script "tool" failing start_tool and script "edax" failing mid-way in for_engine
	CHECK(write_file(games, "script_old\n"));
	set_tool_exe(dir + L"\\missing-tool.exe");
	const int temp_before_script = count_temp(L"f");
	CHECK(!a->script_command("tool base correct \"my games.txt\" 24", 1, &err));
	CHECK(a->moves_after_job_.empty() && count_temp(L"f") == temp_before_script);
	set_tool_exe(self);
	CHECK(write_file(games, "script_new\n"));
	CHECK(a->start_tool("bench 1", L"bench"));
	a->tool_ended(false);
	CHECK(read_file(games, &text) && text == "script_new\n");

	start_engine(*a);
	CHECK(!a->script_command("edax book save \"my book.dat\" \"unclosed", 1, &err));
	CHECK(a->moves_after_job_.empty());

	// 5) learn_command (LearnExport / BookSaveAs) cancelled at confirmation leaves no move or temp folder
	const int r_before = count_temp(L"r");
	a->log_.clear();
	a->pick_save_hook_ = [&](const std::wstring &) { return exp; };
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDCANCEL; };
	a->learn_command(cmd::LearnExport);
	CHECK(a->moves_after_job_.empty() && count_temp(L"r") == r_before);
	a->start_learning("book negamax");
	a->learning_ended();
	CHECK(!logged(*a, lang::f("log.file_not_replaced", {exp})));

	a->pick_save_hook_ = [&](const std::wstring &) { return book; };
	a->learn_command(cmd::BookSaveAs);
	CHECK(a->moves_after_job_.empty());

	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// Script "base append" and "base unique" treat their second file like "base convert": FileUse::Rewrite when it
// already exists (whether the first file is quoted or not), and FileUse::Read for the first file.
static void test_script_base_append_unique()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring dir = a->temp_dir_ + L"\\ng baseau sp";
	const std::wstring in = dir + L"\\in.txt", spaced_in = dir + L"\\my in.txt", out = dir + L"\\my out.txt";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	CHECK(write_file(in, "f5d6\n") && write_file(spaced_in, "f5d6\n") && write_file(out, "e6f4\n"));
	a->script_dir_ = dir;
	std::wstring err;
	std::string copy;
	for (const char *sub : {"append", "unique"}) {
		const std::string base = std::string("tool base ") + sub + " ";
		// first unquoted, second quoted: second is FileUse::Rewrite
		CHECK(a->script_command(base + "in.txt \"my out.txt\"", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == out);
		if (!a->moves_after_job_.empty()) CHECK(read_file(a->moves_after_job_[0].from, &copy) && copy == "e6f4\n");
		a->stop_tool();
		CHECK(a->moves_after_job_.empty());
		// both quoted: first is Read, second is Rewrite
		CHECK(a->script_command(base + "\"my in.txt\" \"my out.txt\"", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == out);
		a->stop_tool();
		// only first quoted: first is Read
		CHECK(a->script_command(base + "\"my in.txt\" out2.txt", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
		a->stop_tool();
	}
	std::filesystem::remove_all(dir, ec);
}

// A .wtb file routed through the temporary folder under FileUse::Rewrite brings its sibling WTHOR.JOU into the same
// temporary subfolder and moves it back alongside the rewritten .wtb file, just like FileUse::Replace.
static void test_rewrite_wthor_jou()
{
	auto a = make_app();
	const std::wstring dir = a->temp_dir_ + L"\\ng wtb rw sp";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring wtb = dir + L"\\my games.wtb", wtb_up = dir + L"\\MY UPPER.WTB", players = dir + L"\\WTHOR.JOU";
	std::string text;

	// existing WTHOR.JOU is copied next to the temporary .wtb and moved back on finish_moves
	CHECK(write_file(wtb, "wtb_old") && write_file(players, "p1"));
	const auto p = a->engine_path_or_say(wtb, App::FileUse::Rewrite, 2);
	CHECK(p && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const App::PendingMove &m = a->moves_after_job_.back();
		CHECK(m.to == wtb && m.also_to == players && !m.also_from.empty());
		const size_t s1 = m.from.find_last_of(L"\\/"), s2 = m.also_from.find_last_of(L"\\/");
		CHECK(s1 != std::wstring::npos && s2 != std::wstring::npos && m.from.substr(0, s1) == m.also_from.substr(0, s2));
		CHECK(read_file(m.from, &text) && text == "wtb_old");
		CHECK(read_file(m.also_from, &text) && text == "p1");
		CHECK(write_file(m.from, "wtb_new") && write_file(m.also_from, "p2"));
		a->finish_moves(2, true);
		CHECK(a->moves_after_job_.empty());
		CHECK(read_file(wtb, &text) && text == "wtb_new" && read_file(players, &text) && text == "p2");
	}

	// uppercase .WTB without an existing WTHOR.JOU: a newly created WTHOR.JOU is also moved back
	delete_file(players);
	CHECK(write_file(wtb_up, "up_old"));
	const auto q = a->engine_path_or_say(wtb_up, App::FileUse::Rewrite, 2);
	CHECK(q && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const App::PendingMove &m = a->moves_after_job_.back();
		CHECK(m.also_to == players && !m.also_from.empty() && !path_exists(m.also_from));
		CHECK(write_file(m.from, "up_new") && write_file(m.also_from, "p_created"));
		a->finish_moves(2, true);
		CHECK(a->moves_after_job_.empty());
		CHECK(read_file(wtb_up, &text) && text == "up_new" && read_file(players, &text) && text == "p_created");
	}
	std::filesystem::remove_all(dir, ec);
}

static std::wstring no_short_name_test_dir(const wchar_t *name)
{
	const size_t slash = self.find_last_of(L"\\/");
	const std::wstring base = slash == std::wstring::npos ? src_dir : self.substr(0, slash);
	return path_join(base, std::wstring(name) + L" " + std::to_wstring(GetCurrentProcessId()));
}

// Script "base problem" and "base tofen": the first file stays FileUse::Read, while an existing output file after
// the first argument is FileUse::Write (matching base.c's fopen(..., "w") overwrite behavior on drives with short
// names), whether the first file is quoted or not.
static void test_script_base_problem_tofen()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring dir = a->temp_dir_ + L"\\ng prob sp";
	const std::wstring in = dir + L"\\in.txt", spaced_in = dir + L"\\my in.txt";
	const std::wstring out_obf = dir + L"\\my out.obf", out_fen = dir + L"\\my out.fen";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	CHECK(write_file(in, "f5d6\n") && write_file(spaced_in, "f5d6\n"));
	a->script_dir_ = dir;
	std::wstring err;
	std::string text;
	const struct {
		const char *sub;
		const char *out_name;
		std::wstring out_path;
	} cases[] = {
		{"problem", "my out.obf", out_obf},
		{"tofen", "my out.fen", out_fen},
	};
	for (const auto &cs : cases) {
		const std::string base = std::string("tool base ") + cs.sub + " ";
		CHECK(write_file(cs.out_path, "old_content\n"));
		// 1) first unquoted, output quoted: output is FileUse::Write (not copied from existing file, overwrites on end)
		CHECK(a->script_command(base + "in.txt 24 \"" + cs.out_name + "\"", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == cs.out_path);
		if (!a->moves_after_job_.empty()) {
			CHECK(!a->moves_after_job_[0].replace && !path_exists(a->moves_after_job_[0].from));
			CHECK(write_file(a->moves_after_job_[0].from, "new_content\n"));
		}
		a->tool_ended(false);
		CHECK(a->moves_after_job_.empty() && read_file(cs.out_path, &text) && text == "new_content\n");

		// 2) both quoted: first stays Read (not in moves_after_job_), output is FileUse::Write; if the engine writes
		// nothing (e.g. out-of-range empties), the existing file stays untouched just like direct fopen("w")
		CHECK(write_file(cs.out_path, "keep_if_unwritten\n"));
		CHECK(a->script_command(base + "\"my in.txt\" 24 \"" + cs.out_name + "\"", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == cs.out_path);
		if (!a->moves_after_job_.empty()) CHECK(!path_exists(a->moves_after_job_[0].from));
		a->tool_ended(false);
		CHECK(a->moves_after_job_.empty() && read_file(cs.out_path, &text) && text == "keep_if_unwritten\n");

		// 3) only first quoted: first stays Read (not in moves_after_job_)
		CHECK(a->script_command(base + "\"my in.txt\" 24 out_plain.txt", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
		a->stop_tool();
	}
	std::filesystem::remove_all(dir, ec);
}

// FileUse::Read of a .wtb routed through temp_dir_ copies sibling WTHOR.JOU and WTHOR.TRN into the same temporary
// subfolder without writing them back, and cleans them up when the job ends or is cancelled.
static void test_read_wthor_companions()
{
	auto a = make_app();
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng wtb read sp");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring wtb = dir + L"\\my games.wtb", wtb_up = dir + L"\\MY UPPER.WTB";
	const std::wstring jou = dir + L"\\WTHOR.JOU", trn = dir + L"\\WTHOR.TRN";
	CHECK(write_file(wtb, "wtb_data") && write_file(jou, "jou_data") && write_file(trn, "trn_data"));
	// ensure this test actually exercises the temp-folder path for FileUse::Read
	CHECK(!engine_path(wtb, true).has_value());

	const auto p = a->engine_path_or_say(wtb, App::FileUse::Read, 2);
	CHECK(p.has_value() && a->moves_after_job_.empty());
	std::string text;
	if (p) {
		const std::wstring tmp_wtb = widen(*p);
		const size_t slash = tmp_wtb.find_last_of(L"\\/");
		CHECK(slash != std::wstring::npos);
		const std::wstring tmp_sub = tmp_wtb.substr(0, slash);
		const std::wstring tmp_jou = path_join(tmp_sub, L"WTHOR.JOU");
		const std::wstring tmp_trn = path_join(tmp_sub, L"WTHOR.TRN");
		// dedicated subfolder inside temp_dir_, holding .wtb + WTHOR.JOU + WTHOR.TRN
		CHECK(tmp_sub != a->temp_dir_ && tmp_sub.size() > a->temp_dir_.size());
		CHECK(read_file(tmp_wtb, &text) && text == "wtb_data");
		CHECK(read_file(tmp_jou, &text) && text == "jou_data");
		CHECK(read_file(tmp_trn, &text) && text == "trn_data");
		// modifying the temp copies must not write anything back to the originals
		CHECK(write_file(tmp_wtb, "changed_w") && write_file(tmp_jou, "changed_j") && write_file(tmp_trn, "changed_t"));
		a->finish_moves(2, true);
		CHECK(read_file(wtb, &text) && text == "wtb_data");
		CHECK(read_file(jou, &text) && text == "jou_data");
		CHECK(read_file(trn, &text) && text == "trn_data");
		CHECK(!path_exists(tmp_wtb) && !path_exists(tmp_jou) && !path_exists(tmp_trn) && !dir_exists(tmp_sub));
	}

	// uppercase .WTB with only WTHOR.JOU (no WTHOR.TRN), cancelled via JobFiles
	delete_file(trn);
	CHECK(write_file(wtb_up, "up_data"));
	{
		App::JobFiles staged;
		const auto q = a->engine_path_or_say(wtb_up, App::FileUse::Read, 2, &staged);
		CHECK(q.has_value() && staged.moves.empty());
		std::wstring tmp_sub, tmp_wtb, tmp_jou, tmp_trn;
		if (q) {
			tmp_wtb = widen(*q);
			tmp_sub = tmp_wtb.substr(0, tmp_wtb.find_last_of(L"\\/"));
			tmp_jou = path_join(tmp_sub, L"WTHOR.JOU");
			tmp_trn = path_join(tmp_sub, L"WTHOR.TRN");
			CHECK(read_file(tmp_wtb, &text) && text == "up_data");
			CHECK(read_file(tmp_jou, &text) && text == "jou_data");
			CHECK(!path_exists(tmp_trn));
		}
		staged.cancel();
		if (q) CHECK(!path_exists(tmp_wtb) && !path_exists(tmp_jou) && !dir_exists(tmp_sub));
	}
	std::filesystem::remove_all(dir, ec);
}

// Read-only temporary copies are kept while the job runs and deleted when the job ends (normal finish, stop, engine
// crash, or window/engine close), including continue_learning's book load; locked files that cannot be deleted are
// left without error for the final temp_dir_ cleanup.
static void test_read_temp_cleanup()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng read clean sp");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring games = dir + L"\\my games.txt";
	const std::wstring book = dir + L"\\my book.dat", dev = book + L".dev";
	CHECK(write_file(games, "f5d6\n") && write_file(book, "b0") && write_file(dev, "b1"));
	CHECK(!engine_path(games, true).has_value() && !engine_path(dev, true).has_value());
	std::filesystem::last_write_time(dev, std::filesystem::last_write_time(book) + std::chrono::seconds(60));

	auto start_tool_read = [&](std::wstring *tmp_out) {
		App::JobFiles files;
		const auto p = a->engine_path_or_say(games, App::FileUse::Read, 2, &files);
		CHECK(p.has_value());
		*tmp_out = p ? widen(*p) : std::wstring();
		CHECK(a->start_tool("base check " + (p ? *p : std::string()) + " 24", L"check", &files));
		CHECK(!tmp_out->empty() && path_exists(*tmp_out));
	};
	// 1a) Tool job: normal end
	std::wstring tmp;
	start_tool_read(&tmp);
	a->tool_ended(false);
	CHECK(!path_exists(tmp));
	// 1b) Tool job: stopped
	start_tool_read(&tmp);
	a->stop_tool();
	CHECK(!path_exists(tmp));
	// 1c) Tool job: engine exits/crashes on its own (self with -q exits with code 1)
	start_tool_read(&tmp);
	for (const ULONGLONG end = GetTickCount64() + 5000; a->tool_busy_ && GetTickCount64() < end; Sleep(1)) {
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(!a->tool_busy_ && !path_exists(tmp));
	// 1d) Tool job: window/engines closed
	start_tool_read(&tmp);
	a->stop_engines();
	CHECK(!a->tool_busy_ && !path_exists(tmp));

	// 2) Main engine learning job: normal end, stop, crash, close
	auto start_learn_read = [&](std::wstring *tmp_out) {
		if (!a->eng_[0].alive) start_engine(*a);
		App::JobFiles files;
		const auto p = a->engine_path_or_say(games, App::FileUse::Read, 0, &files);
		CHECK(p.has_value());
		*tmp_out = p ? widen(*p) : std::wstring();
		a->start_learning("book add " + (p ? *p : std::string()), &files);
		CHECK(a->learning_ && !tmp_out->empty() && path_exists(*tmp_out));
	};
	// 2a) normal end
	start_learn_read(&tmp);
	a->learning_ended();
	CHECK(!a->learning_ && !path_exists(tmp));
	// 2b) stopped
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	start_learn_read(&tmp);
	a->stop_learning();
	CHECK(!a->learning_ && !path_exists(tmp));
	a->eng_[0].proc.close(0);
	a->eng_[0].alive = false;
	// 2c) engine crashed (ended event)
	start_learn_read(&tmp);
	a->on_engine(engine_tag(0, a->eng_[0].generation), 1);
	CHECK(!a->learning_ && !path_exists(tmp));
	a->eng_[0].proc.close(0);
	// 2d) window/main engine closed
	start_learn_read(&tmp);
	a->close_main_engine({});
	CHECK(!a->learning_ && !path_exists(tmp));

	// 3) continue_learning (book load): normal finish, stop, crash, close (without save and with save)
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "book", narrow(book));
	const long long now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	a->ini_.set("learn", "last_command", "book deviate 2 4");
	a->ini_.set("learn", "last_start", Position{}.to_board_string());
	a->ini_.set("learn", "last_moves", "");
	a->ini_.set("learn", "last_book", narrow(book));
	a->ini_.set("learn", "last_started", std::to_string(now - 3600));
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	auto find_newest_f_copy = [&]() -> std::wstring {
		std::wstring found;
		for (const auto &e : std::filesystem::directory_iterator(a->temp_dir_, ec)) {
			const std::wstring n = e.path().filename().wstring();
			if (n.starts_with(L"f") && n.ends_with(L".dev")) found = e.path().wstring();
		}
		return found;
	};
	auto begin_continue = [&](const wchar_t *eng_args, std::wstring *tmp_out) {
		a->eng_[0].proc.close(0);
		a->eng_[0].book_arg.clear();
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) {}
		a->learning_ = false;
		a->forget_main_requests();
		start_engine(*a, eng_args);
		a->continue_learning();
		CHECK(a->load_wait_.end_id != 0);
		*tmp_out = find_newest_f_copy();
		CHECK(!tmp_out->empty() && path_exists(*tmp_out));
	};
	// 3a) normal load finish
	begin_continue(L"--engine load ok", &tmp);
	for (const ULONGLONG end = GetTickCount64() + 10000; a->load_wait_.end_id && GetTickCount64() < end; Sleep(1)) {
		for (MSG m{}; a->load_wait_.end_id && PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);)
			a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->load_wait_.end_id == 0 && !path_exists(tmp));
	// 3b) stopped while loading
	begin_continue(L"--engine deaf 5000", &tmp);
	a->stop_learning();
	CHECK(a->load_wait_.end_id == 0 && !path_exists(tmp));
	// 3c) engine crashed while loading
	begin_continue(L"--engine load end", &tmp);
	for (const ULONGLONG end = GetTickCount64() + 10000; a->load_wait_.end_id && GetTickCount64() < end; Sleep(1)) {
		for (MSG m{}; a->load_wait_.end_id && PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);)
			a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->load_wait_.end_id == 0 && !path_exists(tmp));
	// 3d) closed while loading (no book save)
	begin_continue(L"--engine deaf 5000", &tmp);
	a->eng_[0].book_changed = false;
	a->close_main_engine({});
	CHECK(a->load_wait_.end_id == 0 && !path_exists(tmp));
	// 3e) closed while loading with book_changed (saving): kept while engine still alive, deleted after end_save
	begin_continue(L"--engine deaf 5000", &tmp);
	a->eng_[0].book_changed = true;
	a->close_main_engine({});
	CHECK(a->book_saving_ && path_exists(tmp));
	a->end_save(true);
	CHECK(!a->book_saving_ && !path_exists(tmp));

	// 4) File still locked when job finishes: no crash/error, stays until handle is closed (final temp_dir_ cleanup)
	const auto locked = a->engine_path_or_say(games, App::FileUse::Read, 2);
	CHECK(locked.has_value());
	if (locked) {
		const std::wstring lp = widen(*locked);
		HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
		                       FILE_ATTRIBUTE_NORMAL, nullptr);
		CHECK(h != INVALID_HANDLE_VALUE);
		a->finish_moves(2, true);
		CHECK(path_exists(lp));  // could not delete while open without FILE_SHARE_DELETE
		if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
		CHECK(delete_file(lp));  // final cleanup removes it once closed
	}
	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// Script "edax book export" (and "b export") uses FileUse::Replace with book_text=true like the menu, protecting an
// existing file against incomplete writes, errors, or stops even on old engines; "book save" stays unchanged.
static void test_script_book_export_replace()
{
	auto a = make_app();
	start_engine(*a);
	const std::wstring dir = a->temp_dir_ + L"\\ng_exp_test";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring out = dir + L"\\existing.txt";
	const std::wstring book = dir + L"\\existing.dat";
	CHECK(write_file(out, "old_export\n") && write_file(book, "old_book"));
	a->script_dir_ = dir;
	std::wstring err;
	std::string text;

	// 1) "edax book export" on an existing plain-name file: FileUse::Replace + book_text
	CHECK(a->script_command("edax book export \"existing.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const App::PendingMove &m = a->moves_after_job_[0];
		CHECK(m.to == out && m.replace && m.book_text && m.job == a->learn_end_id_);
		// incomplete output (no "% depth <n>\n") must not replace the existing file
		CHECK(write_file(m.from, "partial export without footer\n"));
	}
	a->learning_ended();
	CHECK(a->moves_after_job_.empty() && read_file(out, &text) && text == "old_export\n");
	CHECK(logged(*a, lang::f("log.file_not_replaced", {out})));

	// 2) "edax b export" with an engine ERROR line must not replace the existing file even with footer
	CHECK(a->script_command("edax b export \"existing.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		CHECK(a->moves_after_job_[0].replace && a->moves_after_job_[0].book_text);
		CHECK(write_file(a->moves_after_job_[0].from, "complete\n% depth 10\n"));
		a->learning_line("ERROR: disk full");
	}
	a->learning_ended();
	CHECK(a->moves_after_job_.empty() && read_file(out, &text) && text == "old_export\n");

	// 3) "edax book export" stopped mid-way must not replace the existing file
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };
	CHECK(a->script_command("edax book export \"existing.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "complete\n% depth 10\n"));
	a->stop_learning();
	CHECK(a->moves_after_job_.empty() && read_file(out, &text) && text == "old_export\n");
	a->eng_[0].proc.close(0);
	start_engine(*a);

	// 4) "edax book export" finishing well with complete book text replaces the existing file
	CHECK(a->script_command("edax book export \"existing.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "new_export\n% depth 12\r\n"));
	a->learning_ended();
	CHECK(a->moves_after_job_.empty() && read_file(out, &text) && text == "new_export\n% depth 12\r\n");

	// 5) "edax book save" is FileUse::Direct (not Replace, not book_text): the engine saves a book under another name,
	// then renames it, so the name goes to it as it is (a large book would not fit in the temporary folder)
	CHECK(a->script_command("edax book save \"existing.dat\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.empty());  // plain path written directly
	CHECK(a->learn_cmd_.starts_with("book save ") && a->learn_cmd_.ends_with("existing.dat"));
	a->learning_ended();
	const std::wstring spaced_book = dir + L"\\my book.dat";
	CHECK(write_file(spaced_book, "old_sb"));
	CHECK(a->script_command("edax book save \"my book.dat\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1 && !a->moves_after_job_[0].replace && !a->moves_after_job_[0].book_text);
	a->learning_ended();

	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// Item 1 (0.43 regression): stopping a book learn (or .wtb book learn) that used a read-only temp copy deletes the
// temp copy; continuing in the same window must recreate the temp copy from the original path (and again if stopped
// a second time).
static void test_continue_learn_temp_read()
{
	namespace fs = std::filesystem;
	auto a = make_app();
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng learn cont sp");
	std::error_code ec;
	fs::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring games = dir + L"\\my games.txt";
	const std::wstring wtb = dir + L"\\my games.wtb", jou = dir + L"\\WTHOR.JOU", trn = dir + L"\\WTHOR.TRN";
	const std::wstring book = dir + L"\\my book.dat", gam = book + L".gam";
	CHECK(write_file(games, "f5d6\n") && write_file(wtb, "wtb_body") && write_file(jou, "jou_body") && write_file(trn, "trn_body"));
	CHECK(write_file(book, "b0") && write_file(gam, "b1"));
	CHECK(!engine_path(games, true).has_value() && !engine_path(wtb, true).has_value());
	fs::last_write_time(gam, fs::last_write_time(book) + std::chrono::seconds(60));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "book", narrow(book));
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };

	auto wait_load = [&] {
		for (const ULONGLONG end = GetTickCount64() + 10000; a->load_wait_.end_id && GetTickCount64() < end; Sleep(1)) {
			for (MSG m{}; a->load_wait_.end_id && PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);)
				a->on_engine(m.wParam, m.lParam);
		}
		CHECK(a->load_wait_.end_id == 0);
	};

	// 1) plain text games file via temp copy: start -> stop -> continue -> stop -> continue -> finish
	start_engine(*a, L"--engine load ok");
	a->pick_open_hook_ = [&](const std::wstring &) { return games; };
	a->learn_command(cmd::LearnLearn);
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book learn "));
	const std::wstring tmp1 = a->learn_cmd_.size() > 11 ? engine_text(a->learn_cmd_.substr(11)) : std::wstring();
	CHECK(!tmp1.empty() && path_exists(tmp1));

	a->stop_learning();
	CHECK(!a->learning_ && !path_exists(tmp1));
	a->eng_[0].proc.close(0);
	a->eng_[0].book_arg.clear();
	MSG m{};
	while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) {}
	start_engine(*a, L"--engine load ok");

	a->continue_learning();
	CHECK(a->load_wait_.end_id != 0);
	wait_load();
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book learn "));
	const std::wstring tmp2 = a->learn_cmd_.size() > 11 ? engine_text(a->learn_cmd_.substr(11)) : std::wstring();
	std::string text;
	CHECK(!tmp2.empty() && path_exists(tmp2) && read_file(tmp2, &text) && text == "f5d6\n");

	// second stop + continue must still recreate a valid copy
	a->stop_learning();
	CHECK(!a->learning_ && !path_exists(tmp2));
	a->eng_[0].proc.close(0);
	a->eng_[0].book_arg.clear();
	while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) {}
	start_engine(*a, L"--engine load ok");
	a->continue_learning();
	CHECK(a->load_wait_.end_id != 0);
	wait_load();
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book learn "));
	const std::wstring tmp3 = a->learn_cmd_.size() > 11 ? engine_text(a->learn_cmd_.substr(11)) : std::wstring();
	CHECK(!tmp3.empty() && path_exists(tmp3) && read_file(tmp3, &text) && text == "f5d6\n");
	a->learning_ended();
	CHECK(!a->learning_ && !path_exists(tmp3));

	// 2) .wtb games file via temp copy: recreated with sibling WTHOR.JOU and WTHOR.TRN
	a->pick_open_hook_ = [&](const std::wstring &) { return wtb; };
	a->learn_command(cmd::LearnLearn);
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book learn "));
	const std::wstring wtmp1 = a->learn_cmd_.size() > 11 ? engine_text(a->learn_cmd_.substr(11)) : std::wstring();
	CHECK(!wtmp1.empty() && path_exists(wtmp1));
	a->stop_learning();
	CHECK(!path_exists(wtmp1));
	a->eng_[0].proc.close(0);
	a->eng_[0].book_arg.clear();
	while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) {}
	start_engine(*a, L"--engine load ok");
	a->continue_learning();
	CHECK(a->load_wait_.end_id != 0);
	wait_load();
	CHECK(a->learning_ && a->learn_cmd_.starts_with("book learn "));
	const std::wstring wtmp2 = a->learn_cmd_.size() > 11 ? engine_text(a->learn_cmd_.substr(11)) : std::wstring();
	const size_t sl = wtmp2.find_last_of(L"\\/");
	const std::wstring wdir2 = sl == std::wstring::npos ? std::wstring() : wtmp2.substr(0, sl);
	CHECK(!wtmp2.empty() && path_exists(wtmp2) && read_file(wtmp2, &text) && text == "wtb_body");
	CHECK(!wdir2.empty() && read_file(path_join(wdir2, L"WTHOR.JOU"), &text) && text == "jou_body");
	CHECK(!wdir2.empty() && read_file(path_join(wdir2, L"WTHOR.TRN"), &text) && text == "trn_body");
	a->learning_ended();
	CHECK(!path_exists(wtmp2) && !dir_exists(wdir2));

	a->eng_[0].proc.close(0);
	fs::remove_all(dir, ec);
}

// Item 2: Write and Rewrite temp copies (and companion WTHOR.JOU) must be discarded when a job is stopped, crashes,
// or reports an ERROR line, leaving the original files intact.
static void test_write_rewrite_discard_on_fail()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng wr fail sp");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring txt = dir + L"\\my out.txt";
	const std::wstring wtb = dir + L"\\my out.wtb", jou = dir + L"\\WTHOR.JOU";
	std::string text;

	// 1) Rewrite stopped: original .wtb and WTHOR.JOU must stay untouched
	CHECK(write_file(wtb, "wtb_orig") && write_file(jou, "jou_orig"));
	CHECK(a->engine_path_or_say(wtb, App::FileUse::Rewrite, 2).has_value() && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const std::wstring tf = a->moves_after_job_[0].from, tj = a->moves_after_job_[0].also_from;
		CHECK(write_file(tf, "wtb_half") && write_file(tj, "jou_half"));
		a->finish_moves(2, false);
		CHECK(!path_exists(tf) && !path_exists(tj));
	}
	CHECK(read_file(wtb, &text) && text == "wtb_orig");
	CHECK(read_file(jou, &text) && text == "jou_orig");

	// 2) Rewrite with engine ERROR: original file must stay untouched
	CHECK(write_file(txt, "txt_orig"));
	CHECK(a->engine_path_or_say(txt, App::FileUse::Rewrite, 2).has_value() && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const std::wstring tf = a->moves_after_job_[0].from;
		CHECK(write_file(tf, "txt_corrupt"));
		a->job_error(2);
		a->finish_moves(2, true);
		CHECK(!path_exists(tf));
	}
	CHECK(read_file(txt, &text) && text == "txt_orig");

	// 3) Write stopped: original file must stay untouched
	CHECK(a->engine_path_or_say(txt, App::FileUse::Write, 2).has_value() && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const std::wstring tf = a->moves_after_job_[0].from;
		CHECK(write_file(tf, "txt_partial"));
		a->finish_moves(2, false);
		CHECK(!path_exists(tf));
	}
	CHECK(read_file(txt, &text) && text == "txt_orig");

	// 4) Write with engine ERROR on .wtb: original .wtb and WTHOR.JOU must stay untouched
	CHECK(a->engine_path_or_say(wtb, App::FileUse::Write, 2).has_value() && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) {
		const std::wstring tf = a->moves_after_job_[0].from, tj = a->moves_after_job_[0].also_from;
		CHECK(write_file(tf, "wtb_err") && write_file(tj, "jou_err"));
		a->job_error(2);
		a->finish_moves(2, true);
		CHECK(!path_exists(tf) && !path_exists(tj));
	}
	CHECK(read_file(wtb, &text) && text == "wtb_orig");
	CHECK(read_file(jou, &text) && text == "jou_orig");

	// 5) Script "tool base append" stopped mid-way must not overwrite destination or WTHOR.JOU
	const std::wstring in = dir + L"\\in.txt";
	CHECK(write_file(in, "f5d6\n"));
	a->script_dir_ = dir;
	std::wstring err;
	CHECK(a->script_command("tool base append in.txt \"my out.wtb\"", 1, &err));
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty())
		CHECK(write_file(a->moves_after_job_[0].from, "wtb_mid") && write_file(a->moves_after_job_[0].also_from, "jou_mid"));
	a->stop_tool();
	CHECK(a->moves_after_job_.empty());
	CHECK(read_file(wtb, &text) && text == "wtb_orig");
	CHECK(read_file(jou, &text) && text == "jou_orig");

	std::filesystem::remove_all(dir, ec);
}

// Item 3: two jobs (e.g. main engine role 0 and tool engine role 2) must not concurrently reserve/write the same
// folder's WTHOR.JOU; the second is refused until the first finishes and writes back WTHOR.JOU.
static void test_wthor_jou_concurrent_write()
{
	auto a = make_app();
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng wthor lock sp");
	const std::wstring other_dir = no_short_name_test_dir(L"ng wthor other sp");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	std::filesystem::remove_all(other_dir, ec);
	make_dir(dir);
	make_dir(other_dir);
	const std::wstring wtb_a = dir + L"\\a.wtb", wtb_b = dir + L"\\b.wtb", jou = dir + L"\\WTHOR.JOU";
	const std::wstring wtb_other = other_dir + L"\\c.wtb";
	CHECK(write_file(wtb_a, "a0") && write_file(wtb_b, "b0") && write_file(jou, "p1") && write_file(wtb_other, "c0"));
	int busy_msgs = 0;
	a->message_hook_ = [&](const std::wstring &, UINT) {
		++busy_msgs;
		return IDOK;
	};

	// role 0 starts writing a.wtb (reserves dir\WTHOR.JOU)
	start_engine(*a);
	{
		App::JobFiles f0;
		const auto p0 = a->engine_path_or_say(wtb_a, App::FileUse::Replace, 0, &f0);
		CHECK(p0.has_value());
		a->start_learning("book extract " + (p0 ? *p0 : std::string()), &f0);
	}
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);

	// while role 0 is active, role 2 cannot start writing b.wtb in the same folder (Replace, Rewrite, or Write)
	for (const App::FileUse use : {App::FileUse::Replace, App::FileUse::Rewrite, App::FileUse::Write}) {
		App::JobFiles f2;
		const auto p2 = a->engine_path_or_say(wtb_b, use, 2, &f2);
		CHECK(!p2.has_value());
	}
	CHECK(busy_msgs == 3);
	CHECK(a->moves_after_job_.size() == 1);

	// nor the file that role 0 writes itself, by any of its names (and any other file)
	const std::wstring txt = dir + L"\\lines.txt";
	{
		App::JobFiles f0, f2;
		CHECK(a->engine_path_or_say(txt, App::FileUse::Write, 0, &f0).has_value());
		a->commit_job_files(0, a->learn_end_id_, f0);
		CHECK(!a->engine_path_or_say(dir + L"\\.\\LINES.txt", App::FileUse::Replace, 2, &f2).has_value() && busy_msgs == 4);
		CHECK(f2.moves.empty() && f2.writes.empty() && a->moves_after_job_.size() == 2);
		a->moves_after_job_.pop_back();
	}

	// a .wtb in a DIFFERENT folder is still allowed concurrently
	{
		App::JobFiles f_other;
		const auto po = a->engine_path_or_say(wtb_other, App::FileUse::Replace, 2, &f_other);
		CHECK(po.has_value());
		f_other.cancel();
	}

	// role 0 finishes and writes back updated WTHOR.JOU ("p1+a")
	if (!a->moves_after_job_.empty())
		CHECK(write_file(a->moves_after_job_[0].from, "a1") && write_file(a->moves_after_job_[0].also_from, "p1+a"));
	a->learning_ended();
	CHECK(!a->learning_ && a->moves_after_job_.empty());

	// now role 2 can proceed and copies the updated WTHOR.JOU ("p1+a")
	std::string text;
	{
		App::JobFiles f2;
		const auto p2 = a->engine_path_or_say(wtb_b, App::FileUse::Replace, 2, &f2);
		CHECK(p2.has_value() && f2.moves.size() == 1);
		if (!f2.moves.empty()) {
			CHECK(read_file(f2.moves[0].also_from, &text) && text == "p1+a");
			CHECK(write_file(f2.moves[0].from, "b1") && write_file(f2.moves[0].also_from, "p1+a+b"));
		}
		a->commit_job_files(2, 99, f2);
		a->finish_moves(2, true, 99);
	}
	CHECK(read_file(wtb_a, &text) && text == "a1");
	CHECK(read_file(wtb_b, &text) && text == "b1");
	CHECK(read_file(jou, &text) && text == "p1+a+b");

	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
	std::filesystem::remove_all(other_dir, ec);
}

// Item 4: while continue_learning is loading the saved book (load_wait_.end_id != 0), starting a new learning or
// script "edax" / "book reduce" must be refused so learn_end_id_ is not overwritten.
static void test_edax_refused_during_load_wait()
{
	namespace fs = std::filesystem;
	auto a = make_app();
	const std::wstring book = a->temp_dir_ + L"ng-lw-book.dat", dev = book + L".dev";
	CHECK(write_file(book, "b0") && write_file(dev, "b1"));
	fs::last_write_time(dev, fs::last_write_time(book) + std::chrono::seconds(60));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "book", narrow(book));
	const long long now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	a->ini_.set("learn", "last_command", "book deviate 2 4");
	a->ini_.set("learn", "last_start", Position{}.to_board_string());
	a->ini_.set("learn", "last_moves", "");
	a->ini_.set("learn", "last_book", narrow(book));
	a->ini_.set("learn", "last_started", std::to_string(now - 3600));
	a->message_hook_ = [&](const std::wstring &, UINT) { return IDOK; };

	start_engine(*a, L"--engine deaf 5000");
	a->continue_learning();
	CHECK(a->load_wait_.end_id != 0 && !a->learning_);

	std::wstring err;
	CHECK(!a->script_command("edax book negamax", 1, &err) && err == lang::t("learn.busy"));
	CHECK(!a->learning_ && a->learn_end_id_ == 0);
	CHECK(!a->script_command("book reduce 2 4", 1, &err) && err == lang::t("learn.busy"));
	CHECK(a->refuse_while_book_busy());

	a->eng_[0].proc.close(0);
	delete_file(book);
	delete_file(dev);
}

// Item 5: each App::prepare() creates a brand-new temp folder (never reusing an existing one with stale r1/out.txt),
// cleans up old folders not held by a running window, and leaves live windows' temp folders untouched.
static void test_temp_dir_unique_and_cleanup()
{
	namespace fs = std::filesystem;
	wchar_t old_tmp[MAX_PATH * 4] = L"", old_temp[MAX_PATH * 4] = L"";
	GetEnvironmentVariableW(L"TMP", old_tmp, static_cast<DWORD>(std::size(old_tmp)));
	GetEnvironmentVariableW(L"TEMP", old_temp, static_cast<DWORD>(std::size(old_temp)));
	const std::wstring priv = std::wstring(old_tmp) + L"ng-iso-temp\\";
	std::error_code ec;
	fs::remove_all(priv, ec);
	make_dir(priv);
	struct RestoreEnv {
		std::wstring t1, t2, dir;
		~RestoreEnv()
		{
			SetEnvironmentVariableW(L"TMP", t1.c_str());
			SetEnvironmentVariableW(L"TEMP", t2.c_str());
			std::error_code e;
			fs::remove_all(dir, e);
		}
	} restore{old_tmp, old_temp, priv};
	SetEnvironmentVariableW(L"TMP", priv.c_str());
	SetEnvironmentVariableW(L"TEMP", priv.c_str());

	// pre-populate stale folders matching current PID (both legacy name and -1) with stale r1\out.txt
	const std::wstring pid_s = std::to_wstring(GetCurrentProcessId());
	const std::wstring stale_legacy = priv + L"nikque-gui-" + pid_s;
	const std::wstring stale_1 = priv + L"nikque-gui-" + pid_s + L"-1";
	const std::wstring dead_locked = priv + L"nikque-gui-999999-1";
	make_dir(stale_legacy);
	make_dir(path_join(stale_legacy, L"r1"));
	CHECK(write_file(path_join(stale_legacy, L"r1\\out.txt"), "stale_legacy"));
	make_dir(stale_1);
	make_dir(path_join(stale_1, L"r1"));
	CHECK(write_file(path_join(stale_1, L"r1\\out.txt"), "stale_1"));
	CHECK(write_file(path_join(stale_1, L".lock"), ""));  // unlocked: from a dead run
	make_dir(dead_locked);
	CHECK(write_file(path_join(dead_locked, L".lock"), ""));  // unlocked: from a dead run
	CHECK(write_file(path_join(dead_locked, L"junk.txt"), "old"));

	auto a1 = std::make_unique<App>();
	std::vector<std::wstring> keep;
	// a name that is not whole "<pid>" or "<pid>-<n>" is a folder of the user (999999: a process there never is)
	for (const auto suffix : {L"backup", L"999999x", L"999999-", L"999999-1.bak", L"999999-1-2", L"999999 1", L"-999999",
	                          L"999999-100001", L"42949672961", L"999999-42949672961", L"0", L"0001", L"\uff11\uff12"}) {
		const auto dir = priv + L"nikque-gui-" + suffix;
		CHECK(make_dir(dir));
		keep.push_back(path_join(dir, L"keep"));
		CHECK(write_file(keep.back(), "keep"));
		if (suffix != std::wstring_view(L"backup")) CHECK(write_file(path_join(dir, L".lock"), ""));
		fs::last_write_time(dir, fs::file_time_type::clock::now() - std::chrono::minutes(2), ec);
		CHECK(!ec);
	}
	// a ".lock" that cannot be locked (a folder here): not known to be of a dead run
	const std::wstring odd_lock = priv + L"nikque-gui-999998";
	CHECK(make_dir(odd_lock) && make_dir(path_join(odd_lock, L".lock")));
	keep.push_back(path_join(odd_lock, L"keep"));
	CHECK(write_file(keep.back(), "keep"));
	const auto unmarked = priv + L"nikque-gui-999999999";
	CHECK(make_dir(unmarked) && write_file(path_join(unmarked, L"keep"), "user"));
	CHECK(a1->prepare());
	CHECK(file_exists(path_join(unmarked, L"keep")));
	for (const auto &f : keep) CHECK(file_exists(f));
	CHECK(!a1->temp_dir_.empty() && dir_exists(a1->temp_dir_));
	CHECK(!same_file(a1->temp_dir_, stale_legacy) && !same_file(a1->temp_dir_, stale_1));
	CHECK(!path_exists(path_join(a1->temp_dir_, L"r1\\out.txt")));
	// 旧版の場所も、利用者が同名で作った場所も残す。
	CHECK(dir_exists(stale_1) && file_exists(path_join(dead_locked, L"junk.txt")));
	// legacy folder with live current PID and no .lock is NOT deleted while PID is alive
	CHECK(dir_exists(stale_legacy));

	// Replace in a1 must never pick up stale content
	const std::wstring target = priv + L"target.txt";
	CHECK(write_file(target, "keep_me"));
	CHECK(a1->replace_path_or_say(target, 2).has_value() && a1->moves_after_job_.size() == 1);
	if (!a1->moves_after_job_.empty()) CHECK(!path_exists(a1->moves_after_job_[0].from));
	CHECK(!a1->finish_moves(2, true));
	std::string text;
	CHECK(read_file(target, &text) && text == "keep_me");

	// a second live App gets its own distinct folder and must NOT delete a1's folder
	auto a2 = std::make_unique<App>();
	a2->prepare();
	CHECK(!a2->temp_dir_.empty() && !same_file(a2->temp_dir_, a1->temp_dir_));
	CHECK(dir_exists(a1->temp_dir_) && dir_exists(a2->temp_dir_));

	// a folder made whose lock cannot be taken (a folder has its name) is not used: the next one is
	auto a3 = std::make_unique<App>();
	static std::wstring blocked;
	blocked.clear();
	CHECK(a3->init_temp_dir([](const std::wstring &dir) {
		if (!make_dir(dir)) return false;
		if (blocked.empty()) {
			blocked = dir;
			CHECK(make_dir(path_join(dir, L".lock")));
		}
		return true;
	}));
	CHECK(!blocked.empty() && blocked != a3->temp_dir_ && a3->temp_lock_.locked() && dir_exists(path_join(blocked, L".lock")));
	// 異常終了を模擬する。印があっても錠がなくなった場所には手を出さない。
	const auto missing_lock = priv + L"nikque-gui-999999997-1";
	const auto stale = a3->temp_dir_;
	a3->temp_lock_.close();
	fs::rename(stale, missing_lock, ec);
	CHECK(!ec && delete_file(path_join(missing_lock, L".lock")));
	CHECK(a3->init_temp_dir());
	CHECK(dir_exists(missing_lock));
	const auto abandoned = a3->temp_dir_;
	a3->temp_lock_.close();
	auto cleaner = std::make_unique<App>();
	CHECK(cleaner->init_temp_dir());
	CHECK(!dir_exists(abandoned));
	auto reused = std::make_unique<App>();
	CHECK(reused->init_temp_dir() && same_file(reused->temp_dir_, abandoned));
	const auto fresh = path_join(reused->temp_dir_, L"fresh");
	CHECK(write_file(fresh, "new"));
	a3->cleanup_temp_dir();  // 古い窓にはもう錠がない。
	CHECK(file_exists(fresh));
	cleaner->cleanup_temp_dir();
	reused->cleanup_temp_dir();
	CHECK(!dir_exists(abandoned));
	const auto mark = L".nikque-gui-temp-v1";
	CHECK(reused->init_temp_dir());
	const auto folder = reused->temp_dir_, busy = path_join(folder, L"busy");
	CHECK(write_file(busy, "hold"));
	HANDLE h = CreateFileW(busy.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(h != INVALID_HANDLE_VALUE);
	reused->cleanup_temp_dir();
	CHECK(dir_exists(path_join(folder, mark)) && file_exists(path_join(folder, L".lock")));
	CloseHandle(h);
	static std::wstring failed;
	CHECK(reused->init_temp_dir([](const std::wstring &dir) {
		if (!make_dir(dir)) return false;
		if (failed.empty()) {
			failed = dir;
			CHECK(write_file(path_join(dir, L".nikque-gui-temp-v1"), "keep"));
		}
		return true;
	}));
	CHECK(!dir_exists(folder));
	CHECK(!path_exists(path_join(failed, L".lock")) && file_exists(path_join(failed, mark)));
	reused->cleanup_temp_dir();
	a1.reset();
	a2.reset();

	// the folder for temporary files is not there: no lock can be taken in it (given up after a few tries, not after
	// making 100000 folders)
	const std::wstring missing = priv + L"missing\\";
	SetEnvironmentVariableW(L"TMP", missing.c_str());
	SetEnvironmentVariableW(L"TEMP", missing.c_str());
	auto a4 = std::make_unique<App>();
	static int tries;
	tries = 0;
	CHECK(!a4->init_temp_dir([](const std::wstring &) { return ++tries > 0; }));
	CHECK(tries == 100 && a4->temp_dir_.empty() && !a4->temp_lock_.locked());
	// the program does not start, and says why
	std::wstring said;
	a4->message_hook_ = [&](const std::wstring &t, UINT) {
		said += t;
		return IDOK;
	};
	CHECK(!a4->prepare() && said == lang::f("err.temp_dir", {missing}));
	lang::load(src_dir, "ja");  // (prepare() ran load_config())
}

// Item 6: when finish_moves fails (incomplete book export or put_in_place failure), a script waiting for that job
// must stop instead of running the next line.
static void test_script_stops_on_move_failure()
{
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	start_engine(*a);
	const NoShortNames no_short;
	const std::wstring dir = no_short_name_test_dir(L"ng scr mv fail sp");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	const std::wstring out = dir + L"\\out.txt";
	const std::wstring spaced_out = dir + L"\\my out.txt";
	const std::wstring in = dir + L"\\in.txt";
	CHECK(write_file(out, "old_export\n") && write_file(spaced_out, "old_conv\n") && write_file(in, "f5d6\n"));
	a->script_dir_ = dir;
	std::wstring err;

	const auto wtb = path_join(a->engine_dir(), L"a.wtb");
	const auto jou = path_join(a->engine_dir(), L"WTHOR.JOU");
	CHECK(write_file(wtb, "games") && write_file(jou, "old"));
	CHECK(a->script_command("tool base append in.txt a.wtb", 1, &err));
	CHECK(a->moves_after_job_.size() == 1);
	std::string text;
	if (!a->moves_after_job_.empty()) {
		const auto &m = a->moves_after_job_.front();
		CHECK(m.to == wtb && m.also_to == jou && read_file(m.from, &text) && text == "games");
		CHECK(write_file(m.from, "partial"));
	}
	const std::wstring lock_file = jou + L".lock";
	CHECK(path_exists(lock_file));
	auto second = make_app();
	second->message_hook_ = [](const std::wstring &, UINT) { return IDOK; };
	const auto other = path_join(a->engine_dir(), L"b.wtb");
	CHECK(!second->replace_path_or_say(other, 0));
	a->stop_tool();
	CHECK(read_file(wtb, &text) && text == "games");
	CHECK(second->replace_path_or_say(other, 0));
	CHECK(path_exists(lock_file));
	CHECK(!second->finish_moves(0, true));
	CHECK(!path_exists(lock_file));  // (nothing of it is left next to the games of the user)
	// a folder that is not there: refused, not said to be in use
	std::wstring refused;
	second->message_hook_ = [&](const std::wstring &t, UINT) {
		refused = t;
		return IDOK;
	};
	const std::wstring nowhere = dir + L"\\none\\c.wtb";
	CHECK(!second->replace_path_or_say(nowhere, 0) && refused == lang::f("err.engine_path", {nowhere}));
	CHECK(second->moves_after_job_.empty() && second->active_writes_.empty());

	for (auto command : {"edax book extract \"a.wtb\"", "edax b extract a.wtb"}) {
		a->script_dir_ = a->engine_dir();
		CHECK(a->script_command(command, 1, &err));
		CHECK(a->moves_after_job_.size() == 1);
		if (!a->moves_after_job_.empty()) {
			const auto &m = a->moves_after_job_.front();
			CHECK(m.replace && !m.book_text && m.also_to == jou && !path_exists(m.from));
			CHECK(write_file(m.from, "new") && write_file(m.also_from, "players"));
		}
		HANDLE held = CreateFileW(wtb.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		CHECK(held != INVALID_HANDLE_VALUE);
		a->learning_ended();
		if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
		CHECK(read_file(jou, &text) && text == "old" && read_file(wtb, &text) && text == "games");
	}
	{
		// no players there before: those of the games that could not be put in place are not left alone
		CHECK(delete_file(jou) && a->script_command("edax book extract a.wtb", 1, &err));
		CHECK(a->moves_after_job_.size() == 1);
		if (!a->moves_after_job_.empty())
			CHECK(write_file(a->moves_after_job_.front().from, "new") && write_file(a->moves_after_job_.front().also_from, "players"));
		HANDLE held = CreateFileW(wtb.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		CHECK(held != INVALID_HANDLE_VALUE);
		a->learning_ended();
		if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
		CHECK(!path_exists(jou) && read_file(wtb, &text) && text == "games");
	}
	a->script_dir_ = dir;
	for (auto failure : {"!@save ok=0\n", "!FATAL ERROR: failed\n"}) {
		for (auto command : {"edax book save", "edax book save \"out.txt\""}) {
			a->script_.push_back({1, "log after_error"});
			CHECK(a->script_command(command, 1, &err));
			if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_.front().from, "partial"));
			feed(*a, failure);
			a->learning_ended();
			pump_app(*a);
			CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_error"));
			CHECK(logged(*a, lang::t("script.stopped")));
			CHECK(read_file(out, &text) && text == "old_export\n");
			a->log_.clear();
		}
	}
	// the tool engine: the file written is whole by its size, but the engine said it failed
	for (const char *failure : {"ERROR: base.c : base_save : 1 :", "FATAL ERROR: base.c : base_save : 1 :", "@save ok=0 file=x"}) {
		a->script_.push_back({1, "log after_tool_error"});
		CHECK(a->script_command("tool base unique in.txt \"my out.txt\"", 1, &err));
		CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
		if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_.front().from, "partial"));
		a->tool_line(failure);
		a->tool_ended(false);
		pump_app(*a);
		CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_tool_error"));
		CHECK(read_file(spaced_out, &text) && text == "old_conv\n");
	}
	// a job that ends without the file it had to write
	a->script_.push_back({1, "log after_missing"});
	CHECK(a->script_command("edax book extract \"out.txt\"", 1, &err));
	a->learning_ended();
	pump_app(*a);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_missing"));
	CHECK(read_file(out, &text) && text == "old_export\n");
	// book reduce: counted, then run as a learning
	a->script_.push_back({1, "log after_reduce"});
	CHECK(a->script_command("book reduce 2 4", 1, &err));
	feed(*a, "!@end id=" + std::to_string(a->reduce_.id) + " kept=6 removed=1541 positions=1547 ms=0\n");
	pump_app(*a);
	CHECK(a->learning_ && a->script_wait_ == App::ScriptWait::Reduce);
	feed(*a, "!ERROR: book.c : book_reduce : 1 :\n");
	a->learning_ended();
	pump_app(*a);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_reduce"));

	// 1) Incomplete book export: next script line must not run
	a->log_.clear();
	a->script_.clear();
	a->script_.push_back({1, "log after_incomplete"});
	CHECK(a->script_command("edax book export \"out.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "truncated\n"));
	a->learning_ended();
	pump_app(*a);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_incomplete"));

	// 2) Complete book export whose put_in_place fails (target locked without sharing): next script line must not run
	a->log_.clear();
	a->script_.clear();
	a->script_.push_back({1, "log after_locked"});
	CHECK(a->script_command("edax book export \"out.txt\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "ok\n% depth 10\n"));
	HANDLE lock = CreateFileW(out.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(lock != INVALID_HANDLE_VALUE);
	a->learning_ended();
	if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
	pump_app(*a);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_locked"));

	// 3) Tool job whose move fails (target locked): waiting script must stop too
	a->log_.clear();
	a->script_.clear();
	a->script_.push_back({1, "log after_tool_fail"});
	CHECK(a->script_command("tool base convert in.txt \"my out.txt\"", 1, &err));
	CHECK(a->tool_busy_ && a->moves_after_job_.size() == 1);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "new_conv\n"));
	HANDLE tlock = CreateFileW(spaced_out.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(tlock != INVALID_HANDLE_VALUE);
	a->tool_ended(false);
	if (tlock != INVALID_HANDLE_VALUE) CloseHandle(tlock);
	pump_app(*a);
	CHECK(a->script_.empty() && a->script_wait_ == App::ScriptWait::None && !logged(*a, L"after_tool_fail"));

	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// Which word of a command of a script is the file it writes, and how it is given: in the temporary folder, then put in
// place, whether a file is there or not; a file written by a command that is not known here too when its name cannot be
// given, and then none written is no failure.
static void test_script_output_words()
{
	const NoShortNames no_short;
	auto a = make_app();
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	start_engine(*a);
	const std::wstring dir = a->temp_dir_ + L"ng out words";
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	make_dir(dir);
	a->script_dir_ = dir;
	const std::wstring lines = dir + L"\\my lines.txt";
	std::wstring err;
	std::string text;
	const struct {
		const char *command, *head, *tail;
	} cases[] = {
		{"edax book extract \"my lines.txt\"", "book extract ", ""},
		{"edax book extract all \"my lines.txt\"", "book extract all ", ""},
		{"edax b extract draw \"my lines.txt\"", "b extract draw ", ""},
		{"edax book deviate2 2 4 export \"my lines.txt\" ends", "book deviate2 2 4 export ", " ends"},
		{"edax base convert in.txt \"my lines.txt\"", "base convert in.txt ", ""},
		{"edax save \"my lines.txt\"", "save ", ""},
	};
	for (const auto &x : cases) {
		for (const bool there : {false, true}) {
			const bool known = std::string_view(x.head) != "save ";
			if (there) CHECK(write_file(lines, "old"));
			else delete_file(lines);
			CHECK(a->script_command(x.command, 1, &err));
			CHECK(a->learning_ && a->learn_cmd_.starts_with(x.head) && a->learn_cmd_.ends_with(x.tail));
			CHECK(a->learn_cmd_.find("my lines") == std::string::npos && a->moves_after_job_.size() == 1);
			if (!a->moves_after_job_.empty()) {
				CHECK(a->moves_after_job_[0].to == lines && a->moves_after_job_[0].optional == !known);
				CHECK(write_file(a->moves_after_job_[0].from, "new"));
			}
			a->learning_ended();
			CHECK(a->moves_after_job_.empty() && read_file(lines, &text) && text == "new");
		}
	}
	// nothing written by a command that may not write: the script goes on
	delete_file(lines);
	a->log_.clear();
	a->script_.push_back({1, "log after_none"});
	CHECK(a->script_command("edax save \"my lines.txt\"", 1, &err));
	a->learning_ended();
	pump_app(*a);
	CHECK(logged(*a, L"after_none") && !logged(*a, lang::f("log.file_not_replaced", {lines})) && !path_exists(lines));
	// a file to read that is not there, in a place that cannot be given: refused, and nothing is left waiting
	int boxes = 0;
	a->message_hook_ = [&](const std::wstring &, UINT) {
		++boxes;
		return IDOK;
	};
	CHECK(!a->script_command("tool base convert \"my lines.txt\" \"my out.txt\"", 1, &err) && !a->tool_busy_);
	CHECK(boxes == 0);  // (a box would stop a script that nobody watches)
	CHECK(a->moves_after_job_.empty() && a->active_writes_.empty() && a->reads_after_job_.empty());
	// "Save the book as": as "book save" of a script
	const std::wstring copy = a->temp_dir_ + L"ng-book-copy.dat";
	a->pick_save_hook_ = [&](const std::wstring &) { return copy; };
	App::JobFiles files;
	std::string command;
	std::wstring warning;
	CHECK(a->book_job(cmd::BookSaveAs, &command, &warning, &files));
	CHECK(command == "book save " + narrow(copy) && files.moves.empty());
	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// Item 7: if WM_FRAME is lost while learning lines wait for the screen, watch_engines() recovers and drains the
// pending lines so learning completion is recognized.
static void test_watch_recovers_lost_wm_frame()
{
	auto a = make_app();
	DestroyWindow(a->hwnd_);
	a->hwnd_ = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 600, 400, nullptr, nullptr, nullptr, nullptr);
	CHECK(a->gfx_.init(a->hwnd_));
	a->gfx_.resize();
	a->layout();
	a->paint();
	start_engine(*a);
	a->learning_ = true;
	a->learn_cmd_ = "book correct";
	a->learn_end_id_ = 79;
	int sent = 0;
	const ULONGLONG end = GetTickCount64() + 10000;
	while (!a->lines_wait_ && GetTickCount64() < end) {
		a->eng_[0].proc.send("!Correcting solved positions..." + std::to_string(++sent) + "\n");
		MSG m{};
		while (PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE)) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(a->lines_wait_ && a->log_frame_waits_);
	// wait for WM_FRAME, then discard it without calling frame_came() to simulate a lost WM_FRAME notification
	MSG fm{};
	bool got_frame = false;
	for (const ULONGLONG wait_end = GetTickCount64() + 3000; !got_frame && GetTickCount64() < wait_end; Sleep(1))
		got_frame = PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_REMOVE) != 0;
	CHECK(got_frame);
	while (PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_REMOVE)) {}

	// now send the learning end marker; because lines_ is non-empty, read_loop will not post another WM_ENGINE
	a->eng_[0].proc.send("!echo: \"M79\" is not on or off; ignored\n");
	Sleep(80);
	for (MSG m{}; PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);) a->on_engine(m.wParam, m.lParam);
	CHECK(a->lines_wait_ && a->learning_);

	// watch_engines() must recover and drain the waiting lines without any WM_FRAME ever being delivered
	for (const ULONGLONG recover_end = GetTickCount64() + 5000; a->learning_ && GetTickCount64() < recover_end; Sleep(10)) {
		while (PeekMessageW(&fm, a->hwnd_, WM_FRAME, WM_FRAME, PM_REMOVE)) {}
		a->watch_engines();
		for (MSG m{}; PeekMessageW(&m, a->hwnd_, WM_ENGINE, WM_ENGINE, PM_REMOVE);) a->on_engine(m.wParam, m.lParam);
	}
	CHECK(!a->lines_wait_ && !a->learning_);

	a->eng_[0].proc.close(0);
	DestroyWindow(a->hwnd_);
}

// Item 8: keep_hash_ defaults to on, ignores legacy keep_hash=0, respects keep_tables=0, saves menu toggles to
// keep_tables, and sends "keep-hash on" to the play engine.
static void test_keep_hash_default_and_config()
{
	CHECK(App().keep_hash_ == true);
	auto a = make_app();
	auto load_ini = [&](const char *text) {
		CHECK(write_file(a->ini_path_, text));
		a->load_config();
	};
	// 1) legacy config.ini with only keep_hash=0 -> on
	a->keep_hash_ = false;
	load_ini("[play]\r\nkeep_hash=0\r\n");
	CHECK(a->keep_hash_ == true);

	// 2) keep_tables=0 -> off
	load_ini("[play]\r\nkeep_tables=0\r\n");
	CHECK(a->keep_hash_ == false);

	// 3) menu toggle off -> save -> reload keeps off; toggle on -> save -> reload keeps on
	load_ini("[play]\r\n");
	CHECK(a->keep_hash_ == true);
	a->on_command(cmd::PlayKeepHash);
	CHECK(a->keep_hash_ == false);
	CHECK(a->save_config());
	{
		Ini check;
		check.load(a->ini_path_);
		CHECK(check.get("play", "keep_tables") == "0");
	}
	a->keep_hash_ = true;
	a->load_config();
	CHECK(a->keep_hash_ == false);

	a->on_command(cmd::PlayKeepHash);
	CHECK(a->keep_hash_ == true);
	CHECK(a->save_config());
	{
		Ini check;
		check.load(a->ini_path_);
		CHECK(check.get("play", "keep_tables") == "1");
	}
	DeleteFileW(a->ini_path_.c_str());

	// 4) play engine receives "keep-hash on" when keep_hash_ is on (and not when off)
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(a->temp_dir_));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring rec = a->temp_dir_ + L"ng-play-stdin.txt";
	struct ClearEnv {
		~ClearEnv() { SetEnvironmentVariableW(L"NG_TEST_RECORD_STDIN", nullptr); }
	} clear_env;
	SetEnvironmentVariableW(L"NG_TEST_RECORD_STDIN", rec.c_str());
	delete_file(rec);
	a->keep_hash_ = true;
	CHECK(a->start_play_engine());
	a->eng_[3].proc.close(2000);
	a->eng_[3].alive = false;
	std::string sent;
	CHECK(read_file(rec, &sent) && sent.find("keep-hash on\n") != std::string::npos);

	delete_file(rec);
	a->keep_hash_ = false;
	CHECK(a->start_play_engine());
	a->eng_[3].proc.close(2000);
	a->eng_[3].alive = false;
	CHECK(read_file(rec, &sent) && sent.find("keep-hash on") == std::string::npos);

	delete_file(rec);
	lang::load(src_dir, "ja");
}

// A: 空白や日本語を含む道の自分の book へ book save が一時フォルダー経由で通ること、ほかの守りがゆるまないこと。
static void test_own_book_save_via_temp()
{
	const NoShortNames no_short;
	auto a = make_app();
	a->write_guard_.enable();
	const std::wstring dir = path_join(a->temp_dir_, L"自分の book 置き場");
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
	CHECK(make_dir(dir));
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "dir", narrow(dir));
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	const std::wstring own = path_join(dir, L"自分の book.dat");
	const std::wstring other = path_join(dir, L"相手の book.dat");
	CHECK(write_file(own, "old-own") && write_file(other, "old-other"));
	a->kind_ = EngineKind::Newedax;
	a->ini_.set("newedax", "book", narrow(own));
	a->ini_.set("nikque", "book", narrow(other));
	start_engine(*a);
	a->script_dir_ = dir;

	std::wstring err;
	std::string text;
	// 1) edax book save で自分の book へ一時フォルダー経由で保存できる。
	a->log_.clear();
	CHECK(a->script_command("edax book save \"" + narrow(own) + "\"", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == own && a->moves_after_job_[0].direct);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "new-own-edax"));
	a->learning_ended();
	CHECK(a->moves_after_job_.empty());
	CHECK(read_file(own, &text) && text == "new-own-edax");
	CHECK(!logged(*a, key_head("log.file_not_moved")));

	// 2) learn book save でも自分の book へ一時フォルダー経由で保存できる。
	a->log_.clear();
	CHECK(a->script_command("learn book save \"" + narrow(own) + "\"", 1, &err));
	CHECK(a->script_command("learn start", 1, &err));
	CHECK(a->learning_ && a->moves_after_job_.size() == 1 && a->moves_after_job_[0].to == own && a->moves_after_job_[0].direct);
	if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_[0].from, "new-own-learn"));
	a->learning_ended();
	CHECK(a->moves_after_job_.empty());
	CHECK(read_file(own, &text) && text == "new-own-learn");
	CHECK(!logged(*a, key_head("log.file_not_moved")));

	// 3) ほかの呼び出しの守りはゆるめない（台本ではダイアログを出さずに断る）。
	int boxes = 0;
	a->message_hook_ = [&](const std::wstring &, UINT) { ++boxes; return IDOK; };
	CHECK(!a->script_command("edax book save \"" + narrow(other) + "\"", 1, &err));
	CHECK(!a->script_command("tool book save \"" + narrow(own) + "\"", 1, &err));
	CHECK(!a->script_command("edax book export \"" + narrow(own) + "\"", 1, &err));
	CHECK(!a->script_command("edax save \"" + narrow(own) + "\"", 1, &err));
	CHECK(boxes == 0);
	const std::wstring scratch = path_join(dir, L"scratch.dat");
	CHECK(write_file(scratch, "tmp"));
	CHECK(!write_file(own, "bad"));
	CHECK(!delete_file(own));
	CHECK(!copy_file(scratch, own));
	CHECK(!move_file(scratch, own));
	CHECK(!move_file(own, path_join(dir, L"moved.dat")));
	CHECK(read_file(own, &text) && text == "new-own-learn");
	CHECK(read_file(other, &text) && text == "old-other");

	a->eng_[0].proc.close(0);
	std::filesystem::remove_all(dir, ec);
}

// B: list_book_written の delete_file が裏のスレッドではなく画面スレッドから呼ばれ、結果に関わらず消されること。
static void test_list_book_delete_on_ui_thread()
{
	auto a = make_app();
	const auto ui_thread = std::this_thread::get_id();
	std::atomic<bool> off_thread{false};
	WriteGuard guard([&](const std::wstring &p, bool allow_own) {
		if (std::this_thread::get_id() != ui_thread) off_thread.store(true);
		return a->book_conflict(p, !allow_own).empty();
	});
	guard.enable();

	const std::wstring file = a->book_lines_file(42);
	CHECK(write_file(file, "f5d6c3d3\n"));
	a->list_book_id_ = 42;
	a->list_book_limit_ = 10;
	a->list_book_start_ = Position{};
	a->list_book_written(false, true, false);
	CHECK(pump_until(*a, [&] { return !a->task_busy_; }, 5000));
	CHECK(!off_thread.load());
	CHECK(!path_exists(file));
	CHECK(a->list_.size() == 1);

	const std::wstring file2 = a->book_lines_file(43);
	CHECK(write_file(file2, "f5d6c3d3\n"));
	a->list_book_id_ = 43;
	a->list_book_written(false, true, false);
	a->cancel_task();
	CHECK(pump_until(*a, [&] { return !a->task_busy_; }, 5000));
	CHECK(!off_thread.load());
	CHECK(!path_exists(file2));
}

// 設定の参照先、\sub.ini、CP932 重複字、0x1A、ログ先の途中保存を調べる。
static void test_safe_engine_settings_strict()
{
	auto a = make_app();
	a->write_guard_.enable();
	const auto root = path_join(a->temp_dir_, L"c-settings");
	const auto nikque = path_join(root, L"nikque"), heath = path_join(root, L"heath");
	CHECK(make_dir(root) && make_dir(nikque) && make_dir(heath));
	for (const char *sec : {"nikque", "newedax"}) {
		a->ini_.set(sec, "exe", narrow(self));
		a->ini_.set(sec, "eval", narrow(self));
	}
	a->ini_.set("nikque", "dir", narrow(nikque));
	a->ini_.set("newedax", "dir", narrow(heath));
	const auto other_book = path_join(nikque, L"book.dat");
	const auto own_book = path_join(heath, L"own.dat");
	CHECK(write_file(other_book, "other") && write_file(own_book, "own"));
	a->kind_ = EngineKind::Newedax;
	a->ini_.set("nikque", "book", narrow(other_book));
	a->ini_.set("newedax", "book", narrow(own_book));

	const auto cfg = path_join(heath, L"edax.ini");
	const auto sub = path_join(heath, L"sub.ini");

	// 1) 1 段目の option-file が在るのに \0 を含む -> 起動を断る。
	{
		std::string nul_sub = "ui-log-file = " + narrow(other_book) + "\n";
		nul_sub.push_back('\0');
		CHECK(write_file(sub, nul_sub));
	}
	CHECK(write_file(cfg, "option-file = sub.ini\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));

	// 2) 1 段目の option-file が在るのに読めない -> 起動を断る。
	CHECK(write_file(sub, "ui-log-file = ok.log\n"));
	CHECK(_wsystem((L"icacls \"" + sub + L"\" /deny *S-1-1-0:(R) >NUL").c_str()) == 0);
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(_wsystem((L"icacls \"" + sub + L"\" /remove:d *S-1-1-0 >NUL").c_str()) == 0);

	// 3) 1 段目の option-file 先が book 自体（守りが断る）-> 起動を断る。
	CHECK(write_file(cfg, "option-file = " + narrow(other_book) + "\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));

	// 4) 1 段目の option-file がドライブ相対（道の形が解けない）-> 起動を断る。
	CHECK(write_file(cfg, "option-file = C:sub.ini\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));

	// 5) \sub.ini（ドライブの根から）をエンジンと同じ所へ解いて見る。
	if (sub.size() > 3 && sub[1] == L':' && sub[2] == L'\\') {
		const std::wstring rooted_sub = sub.substr(2);
		CHECK(write_file(sub, "ui-log-file = " + narrow(other_book) + "\n"));
		CHECK(write_file(cfg, "option-file = " + narrow(rooted_sub) + "\n"));
		CHECK(!a->engine_files_ok(EngineKind::Newedax));
		CHECK(write_file(sub, "ui-log-file = ok.log\n"));
		CHECK(a->engine_files_ok(EngineKind::Newedax));
		const std::wstring rooted_book = other_book.substr(2);
		CHECK(write_file(cfg, "ui-log-file = " + narrow(rooted_book) + "\n"));
		CHECK(!a->engine_files_ok(EngineKind::Newedax));
	}

	// 6) Windows の 0x1A より後ろの行はエンジンと同じく読まない。
	CHECK(write_file(cfg, std::string_view("ui-log-file = ok.log\n\x1a\nui-log-file = " + narrow(other_book) + "\n")));
	CHECK(a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(cfg, std::string_view("ui-log-file = " + narrow(other_book) + "\n\x1a\nui-log-file = ok.log\n")));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));

	// 7) ログ先が book の途中保存名、またはログ先の補助ファイルが book の別名のとき起動を断る。
	CHECK(write_file(cfg, "ui-log-file = " + narrow(other_book) + ".dev2\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	const auto aux_link = path_join(heath, L"run.log.saving.123");
	CHECK(CreateHardLinkW(aux_link.c_str(), other_book.c_str(), nullptr));
	CHECK(write_file(cfg, "ui-log-file = run.log\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(DeleteFileW(aux_link.c_str()));

	// 8) CP932 重複文字（0xFA58 = ㈱ -> U+3231、往復で 0x878A に変わる）を含む道でも、book なら断り、通常ログなら通す。
	if (engine_code_page() == 932) {
		const auto cp_dir = path_join(root, L"\u3231");
		const auto cp_book = path_join(cp_dir, L"book.dat");
		CHECK(make_dir(cp_dir) && write_file(cp_book, "cp932-book"));
		a->ini_.set("nikque", "book", narrow(cp_book));
		const auto prefix_acp = acp(root);
		CHECK(prefix_acp.has_value());
		if (prefix_acp) {
			const std::string dup_book = *prefix_acp + "\\\xfa\x58\\book.dat";
			const std::string dup_ok = *prefix_acp + "\\\xfa\x58\\ok.log";
			CHECK(acp(engine_text(dup_book)) != dup_book);
			CHECK(write_file(cfg, "ui-log-file = " + dup_book + "\n"));
			CHECK(!a->engine_files_ok(EngineKind::Newedax));
			CHECK(write_file(cfg, "ui-log-file = " + dup_ok + "\n"));
			CHECK(a->engine_files_ok(EngineKind::Newedax));
			CHECK(!a->queued_book_conflict("save " + dup_ok));
			CHECK(a->queued_book_conflict("save " + dup_book));
			const std::string dup_sub = *prefix_acp + "\\\xfa\x58\\sub.ini";
			CHECK(write_file(path_join(cp_dir, L"sub.ini"), "ui-log-file = " + dup_book + "\n"));
			CHECK(write_file(cfg, "option-file = " + dup_sub + "\n"));
			CHECK(!a->engine_files_ok(EngineKind::Newedax));
			CHECK(write_file(path_join(cp_dir, L"sub.ini"), "ui-log-file = " + dup_ok + "\n"));
			CHECK(a->engine_files_ok(EngineKind::Newedax));
		}
		a->ini_.set("nikque", "book", narrow(other_book));
	}

	// 9) 参照先が無ければ警告を記録してそのまま起動する。
	a->log_.clear();
	CHECK(write_file(cfg, "option-file = no-such-file.ini\n"));
	CHECK(a->engine_files_ok(EngineKind::Newedax));
	CHECK(logged(*a, lang::f("log.engine_option_file_skip", {path_join(heath, L"no-such-file.ini")})));

	// 相対名の基準は入れ子でもエンジンの作業フォルダー。兄弟からの再読は循環ではない。
	const auto deep = path_join(nikque, L"nested settings.ini");
	CHECK(write_file(cfg, "o sub.ini\no SUB.ini\n"));
	CHECK(write_file(sub, "\xef\xbb\xbfSET Option_File　＝ ..\\nikque\\nested settings.ini # 注釈\n"));
	CHECK(write_file(deep, "ui-log-file = ok.log\n") && a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "UI_LOG_FILE .\\OWN.DAT\n") && !a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "o .\\SUB.ini\n") && !a->engine_files_ok(EngineKind::Newedax));
	const auto weights = path_join(heath, L"evaluation weights.bin");
	CHECK(write_file(weights, "weights"));
	a->ini_.set("newedax", "eval", narrow(weights));
	a->list_file_ = path_join(heath, L"games.custom");
	CHECK(write_file(a->list_file_, "games"));
	CHECK(write_file(deep, "search-log-file = evaluation weights.bin\n") && !a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "ggs-log-file = GAMES.custom\n") && !a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(deep, "ui-log-file = record.bin\n") && write_file(cfg, "o sub.ini\ngame-file = record.bin\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(path_join(heath, L"match.GGF"), "games") && write_file(deep, "ui-log-file = match.ggf\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax));
	const auto games = path_join(heath, L"input.txt");
	App::JobFiles files;
	CHECK(write_file(games, "games") && a->engine_path_or_say(games, App::FileUse::Read, 2, &files));
	CHECK(write_file(deep, "ui-log-file = input.txt\n"));
	CHECK(!a->engine_files_ok(EngineKind::Newedax, &files));
	CHECK(write_file(deep, "ui-log-file = ok.log\n") && a->engine_files_ok(EngineKind::Newedax, &files));
	files.cancel();
	wchar_t short_name[MAX_PATH];
	const auto len = GetShortPathNameW(weights.c_str(), short_name, MAX_PATH);
	if (len && len < MAX_PATH && !same_file(short_name, weights)) {
		CHECK(write_file(deep, "ui-log-file = " + narrow(file_name(short_name)) + "\n"));
		CHECK(!a->engine_files_ok(EngineKind::Newedax));
		std::puts("8.3 option-file OK");
	} else {
		// 短い名前を発行しないドライブでも、同じ実体を指す別名を試す。
		CHECK(CreateHardLinkW(path_join(heath, L"EVALUA~1.BIN").c_str(), weights.c_str(), nullptr));
		CHECK(write_file(deep, "ui-log-file = evalua~1.bin\n") && !a->engine_files_ok(EngineKind::Newedax));
		std::puts("8.3 option-file 代替：ハードリンク");
	}
	// edax.ini を含めて 16 個。最後のログも検査し、17 個目は断る。
	for (int i = 1; i < 16; ++i) {
		const auto here = i == 1 ? cfg : path_join(heath, std::to_wstring(i) + L".ini");
		CHECK(write_file(here, "o " + std::to_string(i + 1) + ".ini\n"));
	}
	const auto last = path_join(heath, L"16.ini");
	CHECK(write_file(last, "ui-log-file = ok.log\n") && a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(last, "ui-log-file = own.dat\n") && !a->engine_files_ok(EngineKind::Newedax));
	CHECK(write_file(sub, "ui-log-file = ok.log\n"));
	CHECK(write_file(last, "o sub.ini\n") && !a->engine_files_ok(EngineKind::Newedax));

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// D: Windows の is_full_path で //server/... を全体の道と見なし、C:foo を全体の道と見なさないこと。
static void test_is_full_path_win()
{
	CHECK(is_full_path(L"C:\\book.dat"));
	CHECK(is_full_path(L"c:/book.dat"));
	CHECK(is_full_path(L"\\\\server\\share\\book.dat"));
	CHECK(is_full_path(L"//server/share/book.dat"));
	CHECK(!is_full_path(L"C:book.dat"));
	CHECK(!is_full_path(L"C:"));
	CHECK(!is_full_path(L"\\book.dat"));
	CHECK(!is_full_path(L"/book.dat"));
	CHECK(!is_full_path(L"1:\\book.dat"));
	CHECK(absolute(L"D:\\edax", "//server/share/book.dat") == L"//server/share/book.dat");
	CHECK(absolute(L"D:\\edax", "C:other.dat") == L"D:\\edax\\C:other.dat");

	auto a = make_app();
	a->write_guard_.enable();
	const auto root = path_join(a->temp_dir_, L"d-fullpath");
	CHECK(make_dir(root));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "dir", narrow(root));
	a->kind_ = EngineKind::Newedax;
	a->ini_.set("nikque", "book", "//localhost/nikque-gui-no-such-share/book.dat");
	CHECK(a->book_file(EngineKind::Nikque18) == L"//localhost/nikque-gui-no-such-share/book.dat");
	CHECK(!a->book_conflict(L"\\\\localhost\\nikque-gui-no-such-share\\book.dat", true).empty());
	CHECK(a->queued_book_conflict("save C:book.dat"));
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// E: book_conflict・engine_aux_conflict の 5 点（ec、末尾の点・空白、フォールバック限定、.store*、長名切り詰め）。
static void test_book_and_aux_conflict_edge_cases()
{
	auto a = make_app();
	a->write_guard_.enable();
	const auto root = path_join(a->temp_dir_, L"e-conflict");
	const auto books = path_join(root, L"books"), out = path_join(root, L"out");
	CHECK(make_dir(root) && make_dir(books) && make_dir(out));
	for (const char *sec : {"nikque", "newedax"}) a->ini_.set(sec, "dir", narrow(root));
	const auto own = path_join(books, L"own.dat");
	const auto future_other = path_join(books, L"not_yet.dat");
	const auto ordinary = path_join(out, L"ordinary.txt");
	CHECK(write_file(own, "own"));
	a->kind_ = EngineKind::Newedax;
	a->ini_.set("newedax", "book", narrow(own));
	a->ini_.set("nikque", "book", narrow(future_other));

	// E②: 未作成の book に対する末尾の点・空白（\\?\ 以外は各要素の末尾を削って照合）。
	CHECK(!a->book_conflict(future_other + L".", true).empty());
	CHECK(!a->book_conflict(future_other + L" ", true).empty());
	CHECK(!a->book_conflict(future_other + L". . ", true).empty());
	CHECK(!a->book_conflict(path_join(root, L"books.\\not_yet.dat."), true).empty());
	CHECK(!a->book_conflict(path_join(books, L"sub.\\..\\not_yet.dat."), true).empty());
	CHECK(a->book_conflict(ordinary + L".", true).empty());
	const auto verbatim = L"\\\\?\\" + std::filesystem::path(future_other).lexically_normal().wstring() + L".";
	CHECK(a->book_conflict(verbatim, true).empty());

	// 相手の book の場所が解けない時（ドライブ相対・見られないフォルダー）は名前だけを比べ、ほかの書き込みは断らない（断ると起動しない）。
	a->ini_.set("nikque", "book", "C:other.dat");
	CHECK(a->book_conflict(ordinary, true).empty() && !a->book_conflict(L"C:other.dat", true).empty());
	const auto locked_dir = path_join(root, L"locked");
	CHECK(make_dir(locked_dir));
	a->ini_.set("nikque", "book", narrow(path_join(locked_dir, L"secret.dat")));
	CHECK(_wsystem((L"icacls \"" + locked_dir + L"\" /deny *S-1-1-0:(RX) >NUL").c_str()) == 0);
	CHECK(a->book_conflict(ordinary, true).empty() && !a->book_conflict(path_join(locked_dir, L"secret.dat"), true).empty());
	CHECK(_wsystem((L"icacls \"" + locked_dir + L"\" /remove:d *S-1-1-0 >NUL").c_str()) == 0);

	// E④: .store で始まる途中保存（.store.recovery も）を照らす。
	const auto rec = own + L".store.recovery";
	CHECK(write_file(rec, "rec"));
	a->ini_.set("nikque", "book", narrow(rec));
	CHECK(a->engine_aux_conflict(own, true));
	a->ini_.set("nikque", "book", narrow(future_other));
	CHECK(DeleteFileW(rec.c_str()));

	// E⑤: book 名が長く file_add_ext が末尾を切り詰める時の名前も照らす（無関係な book なら通す）。
	const auto long_root = path_join(root, L"l");
	CHECK(make_dir(long_root));
	const auto base_acp = acp(long_root);
	if (base_acp && base_acp->size() + 20 < 252) {
		const size_t pad = 252 - base_acp->size() - 5;  // "\" + pad*'a' + ".dat" => 252 bytes
		const std::wstring long_book = long_root + L"\\" + std::wstring(pad, L'a') + L".dat";
		const auto long_acp = acp(long_book);
		CHECK(long_acp && long_acp->size() == 252);
		if (long_acp) {
			a->ini_.set("newedax", "book", *long_acp);
			a->ini_.set("nikque", "book", narrow(future_other));
			CHECK(!a->engine_aux_conflict(long_book, true));
			// file_add_ext(252 bytes, ".play-to") -> 251 bytes + ".play-to" (259 bytes)
			const std::wstring trunc_play = widen(long_acp->substr(0, 251) + ".play-to");
			a->ini_.set("nikque", "book", narrow(trunc_play));
			CHECK(a->engine_aux_conflict(long_book, true));
			// file_add_ext(file_add_ext(252 bytes, ".learn"), ".tmp") -> 252 bytes + ".le.tmp" (259 bytes)
			const std::wstring trunc_learn_tmp = widen(*long_acp + ".le.tmp");
			a->ini_.set("nikque", "book", narrow(trunc_learn_tmp));
			CHECK(a->engine_aux_conflict(long_book, true));
		}
	}

	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// G: remove_temp_dir が壊れたリンク（ジャンクション）の残存を見落とさないこと、ACL 非対応ドライブで権限警告を出さないこと。
static void test_temp_dir_broken_link_and_no_acl_volume()
{
	namespace fs = std::filesystem;
	// G.2: 一時フォルダー内に消せなかった壊れたジャンクションが残る時、印と .lock も残して次回回収に回すこと。
	{
		wchar_t old_tmp[MAX_PATH * 4] = L"", old_temp[MAX_PATH * 4] = L"";
		GetEnvironmentVariableW(L"TMP", old_tmp, static_cast<DWORD>(std::size(old_tmp)));
		GetEnvironmentVariableW(L"TEMP", old_temp, static_cast<DWORD>(std::size(old_temp)));
		const std::wstring priv = std::wstring(old_tmp) + L"ng-broken-link\\";
		std::error_code ec;
		fs::remove_all(priv, ec);
		CHECK(make_dir(priv));
		struct RestoreEnv {
			std::wstring t1, t2, dir;
			~RestoreEnv()
			{
				SetEnvironmentVariableW(L"TMP", t1.c_str());
				SetEnvironmentVariableW(L"TEMP", t2.c_str());
				std::error_code e;
				fs::remove_all(dir, e);
			}
		} restore{old_tmp, old_temp, priv};
		SetEnvironmentVariableW(L"TMP", priv.c_str());
		SetEnvironmentVariableW(L"TEMP", priv.c_str());

		auto a = std::make_unique<App>();
		CHECK(a->init_temp_dir());
		const auto folder = a->temp_dir_;
		const auto gone = priv + L"gone-target";
		const auto dangling = path_join(folder, L"dangling");
		CHECK(make_dir(gone));
		CHECK(_wsystem((L"cmd /c mklink /J \"" + dangling + L"\" \"" + gone + L"\" >NUL").c_str()) == 0);
		CHECK(RemoveDirectoryW(gone.c_str()) != 0);
		CHECK(!fs::exists(dangling, ec));  // リンク先は無い
		{
			WriteGuard block([&](const std::wstring &p, bool) { return !same_file(p, dangling); });
			block.enable();
			a->cleanup_temp_dir();
		}
		CHECK(dir_exists(path_join(folder, L".nikque-gui-temp-v1")));
		CHECK(file_exists(path_join(folder, L".lock")));
		RemoveDirectoryW(dangling.c_str());
		fs::remove_all(folder, ec);
	}

	// G.5: アクセス許可を持たないドライブ（FAT32/exFAT 等）では DACL 取得・引き継ぎと権限警告を行わないこと。
	{
		struct ResetAclProbe {
			~ResetAclProbe() { set_volume_acl_probe({}); }
		} reset_probe;
		auto a = make_app();
		CHECK(volume_supports_acls(a->temp_dir_));
		const auto file = path_join(a->temp_dir_, L"no_acl_warn.txt");
		CHECK(write_file(file, "v1"));
		auto get_control = [&] {
			DWORD bytes = 0;
			GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &bytes);
			std::vector<BYTE> data(bytes);
			SECURITY_DESCRIPTOR_CONTROL control{};
			DWORD rev = 0;
			if (bytes && GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, data.data(), bytes, &bytes))
				GetSecurityDescriptorControl(data.data(), &control, &rev);
			return control;
		};
		auto protect_dacl = [&] {
			DWORD bytes = 0;
			GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, nullptr, 0, &bytes);
			std::vector<BYTE> data(bytes);
			PACL acl = nullptr;
			BOOL present = FALSE, defaulted = FALSE;
			CHECK(bytes && GetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, data.data(), bytes, &bytes));
			CHECK(GetSecurityDescriptorDacl(data.data(), &present, &acl, &defaulted) && present && acl);
			auto mutable_path = file;
			if (acl)
				CHECK(SetNamedSecurityInfoW(mutable_path.data(), SE_FILE_OBJECT,
				                            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl,
				                            nullptr) == ERROR_SUCCESS);
		};
		// ACL 対応ドライブ（NTFS）: 保護された DACL を引き継ぎ、警告なし。
		protect_dacl();
		CHECK((get_control() & SE_DACL_PROTECTED) != 0);
		a->log_.clear();
		CHECK(a->replace_path_or_say(file, 0));
		if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_.front().from, "v2"));
		CHECK(a->finish_moves(0));
		CHECK((get_control() & SE_DACL_PROTECTED) != 0);
		CHECK(!logged(*a, lang::f("log.file_permissions", {file})));
		std::string text;
		CHECK(read_file(file, &text) && text == "v2");

		// ACL 非対応ドライブを模擬: DACL 取得・引き継ぎをスキップし、警告も出ずに置換が成功する。
		set_volume_acl_probe([](const std::wstring &) -> std::optional<bool> { return false; });
		CHECK(!volume_supports_acls(file));
		a->log_.clear();
		CHECK(a->replace_path_or_say(file, 0));
		if (!a->moves_after_job_.empty()) CHECK(write_file(a->moves_after_job_.front().from, "v3"));
		CHECK(a->finish_moves(0));
		CHECK((get_control() & SE_DACL_PROTECTED) == 0);
		CHECK(!logged(*a, lang::f("log.file_permissions", {file})));
		CHECK(read_file(file, &text) && text == "v3");
	}
}

static void test_learn_bar_cp932()
{
	lang::load(src_dir, "ja");
	auto a = make_app();
	const auto cmd = engine_command("book deviate2 2 4 export 日本語.txt");
	CHECK(cmd.has_value());
	if (!cmd) return;
	a->learning_ = true;
	a->learn_keeps_book_ = true;
	a->learn_cmd_ = *cmd;
	a->learn_progress_ = L"50%";
	const std::wstring bar = learn_bar_text(*a, L"0:01");
	CHECK(bar.find(L"書き出し中：") != std::wstring::npos);
	CHECK(bar.find(L"日本語.txt") != std::wstring::npos);
	CHECK(bar.find(L'\ufffd') == std::wstring::npos);
}

int main(int argc, char **argv)
{
	wchar_t exe[MAX_PATH * 4];
	GetModuleFileNameW(nullptr, exe, MAX_PATH * 4);
	self = exe;
	if (argc == 3 && std::string(argv[1]) == "--replay") {
		lang::load(L".", "ja");
		const int r = replay(widen(argv[2]));
		std::printf(r ? "%d failures\n" : "all passed\n", failures);
		return r;
	}
	if (argc == 4 && std::string(argv[1]) == "--glow") {
		lang::load(widen(argv[3]), "ja");
		return glow_measure(widen(argv[2]));
	}
	if (argc == 4 && std::string(argv[1]) == "--real") {
		lang::load(L".", "ja");
		const int r = real_engine(widen(argv[2]), widen(argv[3]));
		std::printf(r ? "%d failures\n" : "all passed\n", failures);
		return r;
	}
	if (argc == 3 && std::string(argv[1]) == "--peek") {
		// the moves of the positions given as "board side" lines on the input, as the book file says (time in ms)
		BookFile file;
		if (!file.open(widen(argv[2]))) {
			std::printf("not usable\n");
			return 1;
		}
		for (std::string s; std::getline(std::cin, s);) {
			Position p;
			if (s.size() < 66) continue;
			p.black = p.white = 0;
			for (int k = 0; k < 64; ++k) {
				if (s[k] == 'X') p.black |= u64{1} << k;
				else if (s[k] == 'O') p.white |= u64{1} << k;
			}
			p.side = s[65] == 'X' ? kBlack : kWhite;
			const ULONGLONG t0 = GetTickCount64();
			const BookPeekAnswer a = book_peek_moves(file, p);
			std::printf("position %s book=%d ms=%llu\n", s.c_str(), a.in_book ? 1 : 0, GetTickCount64() - t0);
			for (const BookPeekMove &e : a.moves)
				std::printf("move %s book=%d leaf=%d value=%d level=%d lines=%lld\n", square_name(e.sq).c_str(), e.in_book ? 1 : 0,
				            e.leaf ? 1 : 0, e.value, e.level, e.lines);
		}
		return 0;
	}
	if (argc > 1 && std::string(argv[1]) == "-q") {
		wchar_t rec[MAX_PATH * 4] = L"";
		if (GetEnvironmentVariableW(L"NG_TEST_RECORD_STDIN", rec, static_cast<DWORD>(std::size(rec))) > 0) {
			FILE *f = _wfsopen(rec, L"wb", _SH_DENYNO);
			for (std::string s; std::getline(std::cin, s);) {
				if (f) {
					std::fputs((s + "\n").c_str(), f);
					std::fflush(f);
				}
				if (s == "quit") break;
			}
			if (f) std::fclose(f);
			return 0;
		}
		// started with the options the GUI gives a real engine: as Edax without its eval file, it says so (without ending
		// the line) and ends
		std::fputs("Cannot open the eval file", stderr);
		return 1;
	}
	if (argc > 1 && std::string(argv[1]) == "--engine") {
		// "--engine deaf [ms]": an engine that reads nothing for 5 s or <ms> (busy, or stuck), then ends
		if (argc > 2 && std::string(argv[2]) == "deaf") {
			Sleep(argc > 3 ? static_cast<DWORD>(std::atoi(argv[3])) : 5000);
			return 0;
		}
		FILE *read =argc > 2 && std::string(argv[2]) == "read" ? _wfsopen(engine_read_file().c_str(), L"wb", _SH_DENYNO) : nullptr;
		// "--engine replace <from> <to>": at "quit", <from> is put in the place of <to> (an engine saves its book as it ends)
		const bool replace = argc == 5 && std::string(argv[2]) == "replace";
		// "--engine slowquit <ms> <file>": at "quit", <file> is made <ms> after, then the engine writes a last line (as
		// Edax its error of the save, or the save with its option -info) and ends (a large book saved)
		// "--engine slowquit <ms> <file> <how>": the save fails: "error" (its ERROR line, the last part not ended by '\n',
		// and the code 0), "crash" (nothing said, the code 3), "said" ("@save ok=0", the code 0), "saidok" (saved, said so)
		const bool slow = (argc == 5 || argc == 6) && std::string(argv[2]) == "slowquit";
		const std::string how = argc == 6 ? argv[5] : "";
		// "--engine load <how>": "book load" answered: "ok" ("@load ok=1"), "fail" ("@load ok=0"), "none" (nothing, an
		// engine before "@load"), "error" (an ERROR line only), "end" (the engine ends); "echo M<n>" answered as Edax does
		const std::string load = argc == 4 && std::string(argv[2]) == "load" ? argv[3] : "";
		for (std::string s; std::getline(std::cin, s);) {
			if (s.starts_with("!")) {
				std::cout << s.substr(1) << std::endl;
			} else if (!load.empty() && s.starts_with("book load ")) {
				const std::string file = s.substr(10);
				if (load == "ok") std::cout << "@load ok=1 file=" << file << std::endl;
				else if (load == "fail") std::cout << "@load ok=0 file=" << file << std::endl;
				else if (load == "error") std::cout << "\nERROR: book.c : book_load : 1 :\nCannot open opening book " << file << std::endl;
				else if (load == "warning") std::cout << "WARNING: Book " << file << " was not loaded; current book retained" << std::endl;
				else if (load == "end") return 1;
			} else if (!load.empty() && s.starts_with("echo ")) {
				std::cout << "WARNING: echo: \"" << s.substr(5) << "\" is not on or off; ignored" << std::endl;
			} else if (replace && s == "quit") {
				MoveFileExA(argv[3], argv[4], MOVEFILE_REPLACE_EXISTING);
			} else if (slow && s == "quit") {
				Sleep(static_cast<DWORD>(std::atoi(argv[3])));
				if (how == "error") {
					std::cout << "Saving book to " << argv[4] << "...\nERROR: book.c : book_save_to : 1 : error #28 : No space left on device\n"
					          << "Cannot write complete book to " << argv[4] << "; existing book was not replaced" << std::flush;
					return 0;
				}
				if (how == "crash") return 3;
				if (how == "said") {
					std::cout << "@save ok=0 file=" << argv[4] << std::endl;
					return 0;
				}
				if (how == "saidok") std::cout << "@save ok=1 file=" << argv[4] << std::endl;
				FILE *f = nullptr;
				if (fopen_s(&f, argv[4], "wb") == 0 && f) std::fclose(f);
				std::cout << "Saving book to " << argv[4] << "...done" << std::endl;
				return 0;
			} else if (read) {
				std::fputs((s + "\n").c_str(), read);
				std::fflush(read);
			}
		}
		if (read) std::fclose(read);
		return 0;
	}
	lang::load(argc > 1 ? widen(argv[1]) : std::wstring(L"."), "ja");
	src_dir = argc > 1 ? widen(argv[1]) : std::wstring(L".");
	std::setvbuf(stdout, nullptr, _IONBF, 0);  // (the lines before a crash are kept)
	const std::wstring run_temp = run_temp_folder();
	if (run_temp.empty()) return 2;
	if (argc == 3 && std::string(argv[2]) == "--book-guard") {
		test_save_permissions();
		test_script_failures();
		test_replace_after_job();
		test_learn_queue();
		test_export_then_learning();
		test_continue_learning();
		test_script_base_append_unique();
		test_script_base_problem_tofen();
		test_script_book_export_replace();
		test_read_temp_cleanup();
		test_write_rewrite_discard_on_fail();
		test_wthor_jou_concurrent_write();
		test_temp_dir_unique_and_cleanup();
		test_script_output_words();
		test_book_and_compare();
		test_book_guard_not_too_strict();
		test_own_book_save_via_temp();
		test_list_book_delete_on_ui_thread();
		test_safe_engine_settings_strict();
		test_is_full_path_win();
		test_book_and_aux_conflict_edge_cases();
		test_unreachable_share_cache();
		test_temp_dir_broken_link_and_no_acl_volume();
		std::error_code ec;
		std::filesystem::remove_all(run_temp, ec);
		std::printf("%d failures\n", failures);
		return failures != 0;
	}
	std::printf("%s\n", "test_engine_default");
	test_engine_default();
	std::printf("%s\n", "test_mixed_lines");
	test_mixed_lines();
	std::printf("%s\n", "test_old_settings");
	test_old_settings();
	std::printf("%s\n", "test_eval_mismatch");
	test_eval_mismatch();
	std::printf("%s\n", "test_settings_keep_counts");
	test_settings_keep_counts();
	std::printf("%s\n", "test_command_letters");
	test_command_letters();
	std::printf("%s\n", "test_stopped_numbers");
	test_stopped_numbers();
	std::printf("%s\n", "test_engine_ended");
	test_engine_ended();
	std::printf("%s\n", "test_engine_lost_names");
	test_engine_lost_names();
	std::printf("%s\n", "test_engine_lost_then_ended");
	test_engine_lost_then_ended();
	std::printf("%s\n", "test_script_tool_not_started");
	test_script_tool_not_started();
	std::printf("%s\n", "test_script_busy_reasons");
	test_script_busy_reasons();
	std::printf("%s\n", "test_engine_files");
	test_engine_files();
	std::printf("%s\n", "test_recompute");
	test_recompute();
	std::printf("%s\n", "test_reduce_script");
	test_reduce_script();
	std::printf("%s\n", "test_deviate_export");
	test_deviate_export();
	std::printf("%s\n", "test_export_then_learning");
	test_export_then_learning();
	std::printf("%s\n", "test_export_while_loading");
	test_export_while_loading();
	std::printf("%s\n", "test_best_export");
	test_best_export();
	std::printf("%s\n", "test_reduce_unknown");
	test_reduce_unknown();
	std::printf("%s\n", "test_reduce_stopped");
	test_reduce_stopped();
	std::printf("%s\n", "test_reduce_damaged");
	test_reduce_damaged();
	std::printf("%s\n", "test_reduce_results");
	test_reduce_results();
	std::printf("%s\n", "test_reduce_not_run");
	test_reduce_not_run();
	std::printf("%s\n", "test_learn_queue");
	test_learn_queue();
	std::printf("%s\n", "test_learn_options");
	test_learn_options();
	std::printf("%s\n", "test_expand_tasks_empty");
	test_expand_tasks_empty();
	std::printf("%s\n", "test_learn_options_later");
	test_learn_options_later();
	std::printf("%s\n", "test_learn_options_emptied");
	test_learn_options_emptied();
	std::printf("%s\n", "test_missing_other_position");
	test_missing_other_position();
	std::printf("%s\n", "test_pv_on_board");
	test_pv_on_board();
	std::printf("%s\n", "test_decimals");
	test_decimals();
	std::printf("%s\n", "test_precision_off");
	test_precision_off();
	std::printf("%s\n", "test_graph_yields");
	test_graph_yields();
	std::printf("%s\n", "test_book_values_first");
	test_book_values_first();
	std::printf("%s\n", "test_main_commands");
	test_main_commands();
	std::printf("%s\n", "test_replace_after_job");
	test_replace_after_job();
	std::printf("%s\n", "test_record_scroll");
	test_record_scroll();
	std::printf("%s\n", "test_tree_kept");
	test_tree_kept();
	test_tree_next();
	test_empty_book();
	test_script_goes_on();
	test_engines_end_together();
	test_rewritten_file_keeps_its_name();
	test_frame_waits();
	test_learning_progress();
	std::printf("%s\n", "test_script_convert_out");
	test_script_convert_out();
	std::printf("%s\n", "test_bookmark_clip_cache");
	test_bookmark_clip_cache();
	std::printf("%s\n", "test_stop_engines_while_learning");
	test_stop_engines_while_learning();
	std::printf("%s\n", "test_tool_nobook_path");
	test_tool_nobook_path();
	std::printf("%s\n", "test_frame_came_no_extra_wait");
	test_frame_came_no_extra_wait();
	std::printf("%s\n", "test_aborted_job_files");
	test_aborted_job_files();
	std::printf("%s\n", "test_script_base_append_unique");
	test_script_base_append_unique();
	std::printf("%s\n", "test_rewrite_wthor_jou");
	test_rewrite_wthor_jou();
	std::printf("%s\n", "test_script_base_problem_tofen");
	test_script_base_problem_tofen();
	std::printf("%s\n", "test_read_wthor_companions");
	test_read_wthor_companions();
	std::printf("%s\n", "test_read_temp_cleanup");
	test_read_temp_cleanup();
	std::printf("%s\n", "test_script_book_export_replace");
	test_script_book_export_replace();
	std::printf("%s\n", "test_continue_learn_temp_read");
	test_continue_learn_temp_read();
	std::printf("%s\n", "test_write_rewrite_discard_on_fail");
	test_write_rewrite_discard_on_fail();
	std::printf("%s\n", "test_wthor_jou_concurrent_write");
	test_wthor_jou_concurrent_write();
	std::printf("%s\n", "test_edax_refused_during_load_wait");
	test_edax_refused_during_load_wait();
	std::printf("%s\n", "test_temp_dir_unique_and_cleanup");
	test_temp_dir_unique_and_cleanup();
	std::printf("%s\n", "test_script_stops_on_move_failure");
	test_script_stops_on_move_failure();
	std::printf("%s\n", "test_script_output_words");
	test_script_output_words();
	std::printf("%s\n", "test_watch_recovers_lost_wm_frame");
	test_watch_recovers_lost_wm_frame();
	std::printf("%s\n", "test_keep_hash_default_and_config");
	test_keep_hash_default_and_config();
	std::printf("%s\n", "test_hits_next_prev");
	test_hits_next_prev();
	std::printf("%s\n", "test_requests_wait_for_book");
	test_requests_wait_for_book();
	std::printf("%s\n", "test_book_file");
	test_book_file();
	std::printf("%s\n", "test_values_while_reading");
	test_values_while_reading();
	std::printf("%s\n", "test_values_marked_book");
	test_values_marked_book();
	std::printf("%s\n", "test_values_not_held_back");
	test_values_not_held_back();
	std::printf("%s\n", "test_book_peek_ended");
	test_book_peek_ended();
	std::printf("%s\n", "test_book_replaced");
	test_book_replaced();
	std::printf("%s\n", "test_close_waits_for_save");
	test_save_permissions();
	test_script_failures();
	test_book_and_compare();
	test_book_guard_not_too_strict();
	std::printf("%s\n", "test_own_book_save_via_temp");
	test_own_book_save_via_temp();
	std::printf("%s\n", "test_list_book_delete_on_ui_thread");
	test_list_book_delete_on_ui_thread();
	std::printf("%s\n", "test_safe_engine_settings_strict");
	test_safe_engine_settings_strict();
	std::printf("%s\n", "test_is_full_path_win");
	test_is_full_path_win();
	std::printf("%s\n", "test_book_and_aux_conflict_edge_cases");
	test_book_and_aux_conflict_edge_cases();
	std::printf("%s\n", "test_unreachable_share_cache");
	test_unreachable_share_cache();
	std::printf("%s\n", "test_temp_dir_broken_link_and_no_acl_volume");
	test_temp_dir_broken_link_and_no_acl_volume();
	test_close_waits_for_save();
	std::printf("%s\n", "test_save_failed");
	test_save_failed();
	std::printf("%s\n", "test_continue_learning");
	test_continue_learning();
	std::printf("%s\n", "test_clock_late_move");
	test_clock_late_move();
	std::printf("%s\n", "test_missing_written");
	test_missing_written();
	std::printf("%s\n", "test_answers_not_whole");
	test_answers_not_whole();
	std::printf("%s\n", "test_opening_marks");
	test_opening_marks();
	std::printf("%s\n", "test_stage_colors");
	test_stage_colors();
	std::printf("%s\n", "test_end_ranges");
	test_end_ranges();
	std::printf("%s\n", "test_record_box");
	test_record_box();
	std::printf("%s\n", "test_graph_drag");
	test_graph_drag();
	std::printf("%s\n", "test_kept_file");
	test_kept_file();
	std::printf("%s\n", "test_gfx_failed");
	test_gfx_failed();
	std::printf("%s\n", "test_config_not_saved");
	test_config_not_saved();
	std::printf("%s\n", "test_send_not_read");
	test_send_not_read();
	std::printf("%s\n", "test_last_line_unended");
	test_last_line_unended();
	std::printf("%s\n", "test_levels");
	test_levels();
	std::printf("%s\n", "test_script_switches");
	test_script_switches();
	std::printf("%s\n", "test_file_helpers");
	test_file_helpers();
	std::printf("%s\n", "test_file_places");
	test_file_places();
	std::printf("%s\n", "test_forward_analysis");
	test_forward_analysis();
	std::printf("%s\n", "test_stop_background");
	test_stop_background();
	std::printf("%s\n", "test_bookmarks");
	test_bookmarks();
	std::printf("%s\n", "test_bookmark_right_click");
	test_bookmark_right_click();
	std::printf("%s\n", "test_bookmark_asked");
	test_bookmark_asked();
	std::printf("%s\n", "test_design_toggle");
	test_design_toggle();
	std::printf("%s\n", "test_play_new_game");
	test_play_new_game();
	std::printf("%s\n", "test_wheel");
	test_wheel();
	std::printf("%s\n", "test_list_add_game");
	test_list_add_game();
	std::printf("%s\n", "test_board_text");
	test_board_text();
	std::printf("%s\n", "test_engine_names");
	test_engine_names();
	std::printf("%s\n", "test_config_names");
	test_config_names();
	std::printf("%s\n", "test_learn_bar_cp932");
	test_learn_bar_cp932();
	{
		std::error_code ec;
		std::filesystem::remove_all(run_temp, ec);
	}
	if (failures) {
		std::printf("%d failures\n", failures);
		return 1;
	}
	std::printf("all passed\n");
	return 0;
}
