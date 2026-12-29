// Book learning on the main engine: the commands of the menu, the progress, stopping and going on from the
// file saved on the way. The search engine keeps giving values meanwhile.
#include "platform.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <utility>

#include "app.h"
#include "form.h"
#include "lang.h"
#include "paths.h"

namespace ng {

// sscanf (the formats here have no %s or %c: sscanf_s takes the same arguments on Windows)
template <class... Args>
int scan_text(const char *s, const char *format, Args... args)
{
#if defined(_WIN32)
	return sscanf_s(s, format, args...);
#else
	return std::sscanf(s, format, args...);
#endif
}

namespace {

// the files a book command saves on the way, next to the book (".dev2" etc.; ".err": book correct, which goes on from it
// since Edax v4.5.5-nikque.29)
constexpr const wchar_t *kSaveSuffixes[] = {L".dev",   L".dev2",  L".dev3",  L".enh",   L".fill",  L".fill2",
                                            L".lexp",  L".play",  L".store", L".gam",   L".leaf",  L".leaf2",
                                            L".leaf3", L".leaf4", L".mrg",   L".dep",   L".err"};

struct SavedFile {
	std::wstring path;
	std::filesystem::file_time_type time{};
};

// the newest of the files saved on the way (path empty when there is none)
SavedFile newest_saved(const std::wstring &book)
{
	SavedFile best;
	std::error_code ec;
	for (const wchar_t *s : kSaveSuffixes) {
		const std::wstring p = book + s;
#if defined(_WIN32)
		const auto t = std::filesystem::last_write_time(p, ec);
#else
		const auto t = std::filesystem::last_write_time(narrow(p), ec);
#endif
		if (ec) continue;
		if (best.path.empty() || t > best.time) best = {p, t};
	}
	return best;
}

std::time_t file_time(std::filesystem::file_time_type t)
{
#if defined(_WIN32)
	const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(t);
#else
	// (libc++ has no clock_cast for the clock of the files)
	const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(std::chrono::file_clock::to_sys(t));
#endif
	return std::chrono::system_clock::to_time_t(sys);
}

std::wstring local_time(std::time_t tt)
{
	std::tm tm{};
	local_tm(tt, &tm);
	wchar_t b[32];
	wcsftime(b, 32, L"%m/%d %H:%M", &tm);
	return b;
}

std::wstring local_time(std::filesystem::file_time_type t)
{
	return local_time(file_time(t));
}

// where book reduce counts from, in the words of the log
std::wstring reduce_place(bool initial)
{
	return lang::t(initial ? "reduce.at.initial" : "reduce.at.here");
}

}  // namespace

bool replaces_book_file(std::string_view commands)
{
	for (size_t at = 0; at <= commands.size();) {
		const size_t end = std::min(commands.find('\n', at), commands.size());
		std::string_view line = commands.substr(at, end - at);
		at = end + 1;
		// the first two words of the line, in small letters as the engine reads them
		std::string w[2];
		for (std::string &word : w) {
			const size_t b = line.find_first_not_of(" \t\r");
			if (b == std::string_view::npos) break;
			const size_t e = std::min(line.find_first_of(" \t\r", b), line.size());
			word = lower(std::string(line.substr(b, e - b)));
			line.remove_prefix(e);
		}
		if (((w[0] == "book" || w[0] == "b") && w[1] == "save") || w[0] == "quit" || w[0] == "q" || w[0] == "exit" || w[0] == "eof")
			return true;
	}
	return false;
}

std::wstring App::book_file(EngineKind k) const
{
	const char *sec = engine_section(k);
	const std::string bk = ini_.get(sec, "book");
	const std::wstring dir = engine_dir(k);
	return bk.empty() ? path_join(dir, L"data\\book.dat") : absolute(dir, bk);
}

std::wstring App::saved_base() const
{
	return eng_[0].book_arg.empty() ? book_file() : eng_[0].book_arg;
}

void App::learn_command(int id)
{
	if (refuse_while_book_busy()) return;
	if (!eng_[0].alive) {
		set_status(lang::t("learn.no_engine"));
		return;
	}
	JobFiles files;
	const std::string xy = " " + std::to_string(loss_x_) + " " + std::to_string(loss_y_);
	std::string c;
	std::wstring warning;
	switch (id) {
	case cmd::LearnDeviate: c = "book deviate" + xy; break;
	case cmd::LearnDeviate2: c = "book deviate2" + xy; break;
	case cmd::LearnDeviate3: c = "book deviate3" + xy; break;
	case cmd::LearnEnhance: c = "book enhance" + xy; break;
	case cmd::LearnLeafExpand: c = "book leaf expand" + xy; break;
	case cmd::LearnFill: c = "book fill 2" + xy; break;
	case cmd::LearnFill2: c = "book fill2 2" + xy; break;
	case cmd::LearnPlay: c = "book play"; break;
	case cmd::LearnStore: c = "book store"; break;
	case cmd::LearnNegamax: c = "book negamax"; break;
	case cmd::LearnFix: c = "book fix"; break;
	case cmd::LearnReduce: reduce_command(); return;
	case cmd::LearnAdd:
	case cmd::LearnLearn:
	case cmd::LearnCheck: {
		const std::wstring f = pick_open(L"*.txt;*.ggf;*.sgf;*.pgn;*.wtb;*.edx\0*.txt;*.ggf;*.sgf;*.pgn;*.wtb;*.edx\0*.*\0*.*\0");
		if (f.empty()) return;
		const auto p = engine_path_or_say(f, FileUse::Read, 0, &files);  // the engine reads the name up to a space
		if (!p) return;
		c = std::string(id == cmd::LearnAdd ? "book add " : id == cmd::LearnLearn ? "book learn " : "book check ") + *p;
		break;
	}
	default:
		if (!book_job(id, &c, &warning, &files)) return;
		break;
	}
	std::wstring ask = lang::f("learn.ask", {engine_text(c), book_file()});
	if (!warning.empty()) ask += L"\n\n" + warning;
	if (message(ask, MB_OKCANCEL | (warning.empty() ? MB_ICONQUESTION : MB_ICONWARNING)) != IDOK)
		return;
	if (refuse_while_book_busy()) return;
	if (!eng_[0].alive) {
		set_status(lang::t("learn.no_engine"));
		return;
	}
	start_learning(c, &files);
}

// the engine plays the game up to the place shown (the commands start from there; book store keeps the game)
void App::start_learning(const std::string &command, JobFiles *files)
{
	start_learning_at(command, game_.start(), moves_to_cursor(), false, files);
}

// the commands (one or more lines) from the position after `moves` from `start`
void App::start_learning_at(const std::string &command, const Position &start, const std::string &moves, bool keeps_book,
                            JobFiles *files)
{
	// (set for each command: a command that ended another way than by its end marker leaves nothing for the next one)
	learn_keeps_book_ = keeps_book;
	if (queued_book_conflict(command)) {
		if (files) files->cancel();
		log(lang::t("err.book_save_conflict"));
		stop_waiting_script(ScriptWait::Learn);
		return;
	}
	// the analyses of the main engine stop here (the engine also stops them before a command changing the book)
	std::string out = stop_main_analyses() + line_commands(start, moves);
	eng_[0].board.reset();
	out += command + "\n";
	learn_end_id_ = new_id();
	// Record any read-only temporary copies used by this command before commit_job_files moves them, so that
	// continue_learning can recreate fresh copies from their original paths after a stop or restart.
	std::vector<std::pair<std::string, std::string>> read_sources;
	if (!learn_keeps_book_ && files) {
		for (const TempRead &r : files->reads)
			if (!r.source.empty() && !r.engine_name.empty())
				read_sources.emplace_back(narrow(engine_text(r.engine_name)), narrow(r.source));
	}
	if (files) commit_job_files(0, learn_end_id_, *files);
	out += "echo M" + std::to_string(learn_end_id_) + "\n";  // answered when the command has ended
	learning_ = true;
	// a command that may replace the book file: the file is closed before the engine reads it (a handle on the file, even
	// one that shares it all, makes the replacing fail), and it is not looked up again until the command has ended
	learn_replaces_book_ = replaces_book_file(command);
	if (learn_replaces_book_) book_peek_.stop();
	if (!keeps_book) eng_[0].book_changed = true;  // (it saves the book as it ends: closing it waits for that)
	learn_cmd_ = command;
	for (auto &ch : learn_cmd_)
		if (ch == '\n') ch = '/';  // several commands on one line
	learn_progress_.clear();
	learn_t0_ = std::chrono::steady_clock::now();
	if (!learn_keeps_book_) {  // (a command that changes the book: the learning to go on with)
		std::string one_line = narrow(engine_text(command));  // a line of config.ini (UTF-8): the lines joined by '|'
		for (auto &ch : one_line)
			if (ch == '\n') ch = '|';
		ini_.set("learn", "last_command", one_line);
		const int prev_reads = ini_.get_int("learn", "last_read_count", 0, 0, 64);
		if (!read_sources.empty() || prev_reads > 0) {
			ini_.set_int("learn", "last_read_count", static_cast<int>(read_sources.size()));
			for (size_t i = 0; i < read_sources.size(); ++i) {
				ini_.set("learn", "last_read_temp" + std::to_string(i), read_sources[i].first);
				ini_.set("learn", "last_read_path" + std::to_string(i), read_sources[i].second);
			}
			for (int i = static_cast<int>(read_sources.size()); i < prev_reads; ++i) {
				ini_.set("learn", "last_read_temp" + std::to_string(i), "");
				ini_.set("learn", "last_read_path" + std::to_string(i), "");
			}
		}
		ini_.set("learn", "last_start", start.to_board_string());
		ini_.set("learn", "last_moves", moves);
		// the book it learns (its files saved on the way are next to it) and when it started (they are not older)
		ini_.set("learn", "last_book", narrow(saved_base()));
		ini_.set("learn", "last_started", std::to_string(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())));
	}
	log(lang::f(learn_keeps_book_ ? "devexp.started" : "learn.started", {engine_text(command)}));
	send(0, out);
	update_menu();
	invalidate();
}

void App::learning_line(const std::string &line)
{
	if (line.starts_with("ERROR") || line.starts_with("FATAL ERROR")) job_error(0);  // (the files the job replaces stay as they are; the line goes on below)
	// the result of book deviate ... export: "Book deviate2 2 4 export ends...finished: 7 lines written (lines.txt)"
	if (line.starts_with("Book deviate") && line.find(" export ") != std::string::npos && line.find("finished:") != std::string::npos) {
		long long n = 0;
		const size_t at = line.find("finished:");
		learn_progress_.clear();
		if (line.find("not in the book", at) != std::string::npos) log(lang::f("devexp.notinbook", {devexp_file_}));
		else if (scan_text(line.c_str() + at, "finished: %lld lines written", &n) == 1)
			log(lang::f("devexp.written", {lang::number(n), devexp_file_}));
		else log(engine_text(line));
		return;
	}
	if (line.starts_with("ERROR: book deviate") && line.find(" export") != std::string::npos) {
		log(lang::f("devexp.failed", {devexp_file_}) + L"（" + engine_text(line) + L"）");
		return;
	}
	// the result of book reduce: "Book reduce 2 4: 19 positions kept, 25184 removed"
	{
		int x = 0, y = 0;
		long long kept = 0, removed = 0;
		if (line.starts_with("Book reduce ") &&
		    scan_text(line.c_str(), "Book reduce %d %d: %lld positions kept, %lld removed", &x, &y, &kept, &removed) == 4) {
			learn_progress_.clear();
			log(lang::f("reduce.done", {lang::number(kept), lang::number(removed), std::to_wstring(x), std::to_wstring(y)}));
			return;
		}
	}
	// the progress ("Book deviate2...11/26 done: ...", "Book deviate 34 todo", one or more lines a round) is shown
	// under the board; only the lines with a result ("...finished: ...", "Fixing book...0 done", "...1 positions
	// added", warnings and errors; not "...402270 (0 error found)", which is progress) go to the log as well
	if (line.starts_with("Book ") || line.find("...") != std::string::npos) {
		learn_progress_ = engine_text(line);
		// (and the lines of a command going on from a book saved before it ended: "Book leaf recalculate4: 12 leaves
		// already searched again by a run that did not end...", "Book learn: the first 3 lines of games.txt ... were learned
		// by a run that did not end...", "Book learn: games.txt is learned to its end: ... removed")
		const bool result = line.find("finished") != std::string::npos || line.ends_with("done") ||
		                    line.find("done (") != std::string::npos || line.find("added") != std::string::npos ||
		                    line.find("did not end") != std::string::npos || line.find("learned to its end") != std::string::npos ||
		                    line.starts_with("WARNING") || line.find("ERROR") != std::string::npos;
		if (result) log(engine_text(line));
		else progress_changed_ = true;  // (drawn after the lines: on_engine)
		return;
	}
	log(lang::t("engine.main") + L": " + engine_text(line));
}

void App::learning_ended()
{
	const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - learn_t0_).count();
	const int job = std::exchange(learn_end_id_, 0);
	learning_ = false;
	log(lang::f(learn_keeps_book_ ? "devexp.ended" : "learn.ended", {engine_text(learn_cmd_), std::to_wstring(s / 60), std::to_wstring(s % 60)}));
	if (!finish_moves(0, true, job)) stop_waiting_script(ScriptWait::Learn);
	learn_progress_.clear();
	if (!learn_keeps_book_) {  // the book has changed: its analyses again
		cache_.clear_book();
		missing_ = MissingList{};
	}
	learn_keeps_book_ = false;
	eng_[0].board.reset();
	update_menu();
	if (learn_options_waiting_) {  // the learning settings changed while it learned (before the next job of the queue)
		learn_options_waiting_ = false;
		send_learn_options();
		log(lang::t("learnopt.sent"));
	}
	if (queue_running_) {
		next_in_queue();  // the next job of the queue (or its end)
		if (learning_) return;
	}
	request_analysis();
	invalidate();
	schedule_script();
}

void App::stop_learning()
{
	if (!learning_ && !load_wait_.end_id) return;  // (also while the file to go on from is loaded)
	const SavedFile saved = newest_saved(saved_base());
	const std::wstring when = saved.path.empty() ? lang::t("learn.never_saved")
	                                             : lang::f("learn.saved_at", {local_time(saved.time), saved.path});
	if (message(lang::f("learn.ask_stop", {when}), MB_OKCANCEL | MB_ICONWARNING) != IDOK)
		return;
	// a book command takes no input to stop: the engine itself is ended, then started again
	const int job = std::exchange(learn_end_id_, 0);
	const int load_job = std::exchange(load_wait_.end_id, 0);
	eng_[0].proc.close(0);
	eng_[0].alive = false;
	learning_ = false;
	queue_running_ = false;  // the jobs left stay in the queue
	learn_progress_.clear();
	forget_main_requests();
	cache_.clear_book();
	log(lang::t("learn.stopped"));
	if (job && !finish_moves(0, false, job)) stop_waiting_script(ScriptWait::Learn);  // (stopped: the files it would replace stay as they are)
	if (load_job) finish_moves(0, false, load_job);
	start_engines();
	update_menu();
	position_changed();
	schedule_script();
}

void App::continue_learning()
{
	if (learning_ || load_wait_.end_id || !eng_[0].alive) return;
	const std::wstring base = saved_base();
	const SavedFile saved = newest_saved(base);
	std::error_code ec;
#if defined(_WIN32)
	const auto book_time = std::filesystem::last_write_time(book_file(), ec);
#else
	const auto book_time = std::filesystem::last_write_time(narrow(book_file()), ec);
#endif
	if (saved.path.empty() || (!ec && saved.time <= book_time)) {
		message(lang::t("learn.nothing_newer"), MB_ICONINFORMATION);
		return;
	}
	// the learning kept is of this book, and the file saved on the way is of it (not of a learning before it)
	const std::string last_book = ini_.get("learn", "last_book");
	std::error_code identity_error;
	const bool same_book = !last_book.empty() && (last_book == narrow(base) ||
	    std::filesystem::equivalent(std::filesystem::u8path(last_book), std::filesystem::u8path(narrow(base)), identity_error));
	if (!same_book) {
		message(lang::f("learn.other_book", {last_book.empty() ? lang::t("learn.book_unknown") : widen(last_book), base}), MB_ICONWARNING);
		return;
	}
	const std::string started_text = ini_.get("learn", "last_started");
	const std::time_t started = static_cast<std::time_t>(std::atoll(started_text.c_str()));
	if (started > 0 && file_time(saved.time) + 2 < started) {  // (2 s: the times of some file systems are coarse)
		message(lang::f("learn.old_saved", {saved.path, local_time(saved.time), local_time(started)}), MB_ICONWARNING);
		return;
	}
	std::string kept = ini_.get("learn", "last_command");
	for (auto &ch : kept)
		if (ch == '|') ch = '\n';
	// If the saved command used temporary read copies, show their original paths when confirming and recreate fresh
	// copies after confirmation (the old copies were deleted when the earlier run stopped or closed).
	struct SavedRead {
		std::string temp_utf8;
		std::wstring source;
	};
	std::vector<SavedRead> saved_reads;
	const int read_count = ini_.get_int("learn", "last_read_count", 0, 0, 64);
	for (int i = 0; i < read_count; ++i) {
		const std::string t = ini_.get("learn", "last_read_temp" + std::to_string(i));
		const std::string p = ini_.get("learn", "last_read_path" + std::to_string(i));
		if (!t.empty() && !p.empty() && kept.find(t) != std::string::npos) saved_reads.push_back({t, widen(p)});
	}
	std::string shown = kept;
	for (const SavedRead &sr : saved_reads) {
		const std::string src_utf8 = narrow(sr.source);
		for (size_t pos = 0; (pos = shown.find(sr.temp_utf8, pos)) != std::string::npos;) {
			shown.replace(pos, sr.temp_utf8.size(), src_utf8);
			pos += src_utf8.size();
		}
	}
	// Validate the non-placeholder parts in the engine's code page before asking.
	auto build_command = [&](JobFiles *resume_files) -> std::optional<std::string> {
		if (saved_reads.empty()) return engine_command(kept);
		std::string out;
		size_t pos = 0;
		std::vector<std::optional<std::string>> mapped(saved_reads.size());
		while (pos < kept.size()) {
			size_t best_pos = std::string::npos, best_idx = 0;
			for (size_t i = 0; i < saved_reads.size(); ++i) {
				const size_t at = kept.find(saved_reads[i].temp_utf8, pos);
				if (at != std::string::npos && at < best_pos) {
					best_pos = at;
					best_idx = i;
				}
			}
			const auto piece = engine_command(std::string_view(kept).substr(pos, best_pos == std::string::npos ? kept.size() - pos : best_pos - pos));
			if (!piece) {
				if (!resume_files) message(lang::t("err.command_letters"), MB_ICONWARNING);
				return std::nullopt;
			}
			out += *piece;
			if (best_pos == std::string::npos) break;
			if (resume_files) {
				if (!mapped[best_idx]) {
					const std::wstring &src = saved_reads[best_idx].source;
					if (!file_exists(src)) {
						message(lang::f("err.engine_path", {src}), MB_ICONWARNING);
						return std::nullopt;
					}
					mapped[best_idx] = engine_path_or_say(src, FileUse::Read, 0, resume_files);
					if (!mapped[best_idx]) return std::nullopt;
				}
				out += *mapped[best_idx];
			}
			pos = best_pos + saved_reads[best_idx].temp_utf8.size();
		}
		return out;
	};
	if (saved_reads.empty()) {
		if (!engine_command(kept)) {
			message(lang::t("err.command_letters"), MB_ICONWARNING);
			return;
		}
	} else if (!build_command(nullptr)) {
		return;
	}
	if (message(lang::f("learn.ask_continue", {saved.path, local_time(saved.time), widen(shown)}), MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
		return;
	if (learning_ || load_wait_.end_id || !eng_[0].alive) return;
	JobFiles resume_files;
	const auto last = build_command(&resume_files);
	if (!last) return;
	JobFiles files;
	const auto path = engine_path_or_say(saved.path, FileUse::Read, 0, &files);  // the engine reads the name up to a space
	if (!path) return;
	// the learning goes on only when the file is loaded: else it would go on with the book as it was. A marker after
	// the command ends the wait (the engine reads no other command while it loads), also with an engine that does
	// not say "@load"
	send(0, stop_main_analyses());
	load_wait_ = LoadWait{};
	load_wait_.end_id = new_id();
	commit_job_files(0, load_wait_.end_id, files);
	load_wait_.file = saved.path;
	load_wait_.command = *last;
	load_wait_.started = started_text;
	load_wait_.resume_files = std::move(resume_files);
	send(0, "book load " + *path + "\necho M" + std::to_string(load_wait_.end_id) + "\n");
	cache_.clear_book();
	log(lang::f("learn.loading", {saved.path}));
	update_menu();
}

void App::load_answered(bool ended)
{
	LoadWait w = std::move(load_wait_);
	load_wait_ = LoadWait{};
	if (w.end_id) finish_moves(0, !ended, w.end_id);
	update_menu();
	// loaded: said so ("@load ok=1"), or an engine that does not say it, without an ERROR line
	std::wstring why;
	if (ended) why = lang::t("learn.load_ended");
	else if (w.said == 0) why = L"@load ok=0";
	else if (w.said != 1 && w.error) why = L"ERROR";
	if (!why.empty()) {
		const std::wstring text = lang::f("learn.load_failed", {w.file, why});
		log(text);
		load_box_ = text;
		set_timer(kTimerLoadBox, 1);
		schedule_script();
		return;
	}
	cache_.clear_book();  // (the analyses of the book loaded)
	if (w.command.empty()) {
		request_analysis();
		return;
	}
	// the same command from the same place
	if (auto start = parse_board_text(ini_.get("learn", "last_start"))) {
		const ParsedMoves pm = parse_moves(ini_.get("learn", "last_moves"));
		Game g;
		replay(g, *start, pm.moves);
		game_ = g;
		game_.go_to(game_.size());
		orient_ = 0;  // the game as it was learned from
	}
	start_learning(w.command, &w.resume_files);
	// (the same learning: its start stays, so that a stop before its next file saved on the way can go on again)
	if (!w.started.empty()) ini_.set("learn", "last_started", w.started);
}

// book reduce: the window of the menu
void App::reduce_command()
{
	using lang::t;
	std::vector<FormField> f(3);
	f[0] = number_field(t("reduce.x"), std::clamp(loss_x_, 0, 129), 0, 129, t("reduce.x.note"));
	f[1] = number_field(t("reduce.y"), std::clamp(loss_y_, 0, 254), 0, 254, t("reduce.y.note"));
	f[2] = choice_field(t("reduce.from"), {t("reduce.from.initial"), t("reduce.from.here")}, 0, t("reduce.from.note"));
	if (!run_form(hwnd_, t("reduce.window"), f)) return;
	reduce_book(std::stoi(f[0].text), std::stoi(f[1].text), f[2].choice == 0, true);
}

bool App::reduce_book(int x, int y, bool initial, bool ask)
{
	if (learning_ || load_wait_.end_id) {
		if (ask) message(lang::t("learn.busy"), MB_ICONINFORMATION);
		return false;
	}
	if (!eng_[0].alive) {
		set_status(lang::t("learn.no_engine"));
		return false;
	}
	if (reduce_.state != ReduceJob::None || x < 0 || x > 129 || y < 0 || y > 254) return false;
	reduce_ = ReduceJob{};
	reduce_.x = x;
	reduce_.y = y;
	reduce_.initial = initial;
	reduce_.ask = ask;
	reduce_.start = initial ? Position{} : game_.start();
	reduce_.moves = initial ? std::string() : moves_to_cursor();
	const Position p = initial ? Position{} : game_.now();
	std::string out;
	reduce_.id = ask_main(out, p, Request::ReduceCount, "book reducecount", "x=" + std::to_string(x) + " y=" + std::to_string(y));
	reduce_.state = ReduceJob::Counting;
	log(lang::f("reduce.counting", {reduce_place(initial), std::to_wstring(x), std::to_wstring(y)}));
	send(0, out);
	update_menu();
	return true;
}

void App::reduce_answer(const Fields &f, bool done)
{
	reduce_.id = 0;
	if (!done || f.num("error").value_or(0)) reduce_.state = done && reduce_.damaged ? ReduceJob::Damaged : ReduceJob::Stopped;
	else if (f.num("notinbook").value_or(0)) reduce_.state = ReduceJob::NotInBook;
	else if (f.num("deep").value_or(0)) reduce_.state = ReduceJob::Deep;
	else reduce_.state = ReduceJob::Counted;
	reduce_.kept = f.num("kept").value_or(0);
	reduce_.removed = f.num("removed").value_or(0);
	reduce_.positions = f.num("positions").value_or(0);
	post(WM_REDUCE);  // (a message box is not shown while the lines of the engine are read)
}

void App::reduce_counted()
{
	using lang::t;
	const ReduceJob r = reduce_;
	if (r.state == ReduceJob::None || r.state == ReduceJob::Counting) return;
	reduce_.state = ReduceJob::None;
	update_menu();
	auto say = [&](const std::wstring &text) {
		log(text);
		if (r.ask) message(text, MB_ICONINFORMATION);
		schedule_script();
	};
	const std::wstring from = reduce_place(r.initial);
	switch (r.state) {
	case ReduceJob::Unknown: say(t("reduce.unknown")); return;
	case ReduceJob::NotInBook: say(lang::f("reduce.notinbook", {from})); return;
	case ReduceJob::Deep: say(lang::f("reduce.deep", {from})); return;
	case ReduceJob::Damaged: say(lang::f("reduce.damaged", {from})); return;
	case ReduceJob::Stopped: log(t("reduce.stopped")); schedule_script(); return;
	default: break;
	}
	const std::wstring xs = std::to_wstring(r.x), ys = std::to_wstring(r.y);
	if (r.removed <= 0) {
		say(lang::f("reduce.nothing", {from, xs, ys, lang::number(r.positions)}));
		return;
	}
	if (r.ask) {
		const int epoch = reduce_epoch_;
		const std::wstring text = lang::f("reduce.ask", {from, xs, ys, lang::number(r.kept), lang::number(r.removed),
		                                                 lang::number(r.positions), book_file()}) +
		                          L"\n\n" + t("warn.book_replaced");
		if (message(text, MB_OKCANCEL | MB_ICONWARNING) != IDOK) return;
		if (epoch != reduce_epoch_) {  // the engine closed (another book, engine) while it was asked: the count is old
			log(t("reduce.stopped"));
			return;
		}
	}
	if (learning_ || load_wait_.end_id || !eng_[0].alive) {  // (started meanwhile, or the engine has gone)
		say(lang::f("reduce.not_run", {t(!eng_[0].alive ? "learn.no_engine" : "learn.busy")}));
		return;
	}
	start_learning_at("book reduce " + std::to_string(r.x) + " " + std::to_string(r.y), r.start, r.moves);
}

// Every missing line of the book tab becomes a job: play up to its position, book store, then the command of
// the stage base with X and Y.
void App::queue_missing()
{
	if (!missing_here()) {
		set_status(lang::t("status.missing_none"));
		return;
	}
	const std::string head = moves_to_cursor();
	const std::string stage = "book " + base_ + " " + std::to_string(loss_x_) + " " + std::to_string(loss_y_);
	const std::string command = "book store\n" + stage;
	for (const auto &ml : missing_.lines) {
		LearnJob j{game_.start(), head, command};
		for (int mv : ml.moves) j.moves += square_name(mv);
		learn_queue_.push_back(std::move(j));
	}
	log(lang::f("queue.added", {std::to_wstring(missing_.lines.size()), std::to_wstring(learn_queue_.size()), widen(stage)}));
	invalidate();
}

void App::next_in_queue()
{
	if (!queue_running_ || learning_ || load_wait_.end_id) return;
	if (learn_queue_.empty()) {
		queue_running_ = false;
		log(lang::t("queue.done"));
		return;
	}
	// (the commands could not be sent: it would be learning without an end, the job gone; the jobs stay)
	if (!eng_[0].alive) {
		queue_running_ = false;
		log(lang::t("learn.no_engine"));
		return;
	}
	JobFiles files;
	std::string command;
	if (!prepare_book_commands(learn_queue_.front().command, &command, &files) || queued_book_conflict(command)) {
		files.cancel();
		queue_running_ = false;
		log(lang::t("err.book_save_conflict"));
		stop_waiting_script(ScriptWait::Learn);
		return;
	}
	LearnJob j = std::move(learn_queue_.front());
	learn_queue_.pop_front();
	start_learning_at(command, j.start, j.moves, false, &files);
}

}  // namespace ng
