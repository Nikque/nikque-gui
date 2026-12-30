// The engines: the main one reads the book (book analyses), the search one reads no book (hint).
// A request is sent once per position; answers are kept in the cache, so a position seen again is shown at once.
#include <cstdio>
#include <filesystem>
#include <utility>

#include "app.h"
#include "lang.h"
#include "measure.h"
#include "paths.h"

namespace ng {

namespace {

// the names of the engines in the log, by their roles (eng_)
constexpr const char *kRoleNames[] = {"engine.main", "engine.search", "engine.tool", "engine.play", "engine.compare"};

// the size of a file, for the log
std::wstring size_text(u64 bytes)
{
	wchar_t s[32];
	if (bytes >= 1u << 30) swprintf(s, std::size(s), L"%.1f GB", static_cast<double>(bytes) / (1u << 30));
	else if (bytes >= 1u << 20) swprintf(s, std::size(s), L"%.1f MB", static_cast<double>(bytes) / (1u << 20));
	else swprintf(s, std::size(s), L"%llu B", static_cast<unsigned long long>(bytes));
	return s;
}

}  // namespace

std::wstring App::engine_dir(EngineKind k) const
{
	const char *sec = engine_section(k);
	const std::string d = ini_.get(sec, "dir");
	if (!d.empty()) return absolute(exe_dir_, d);
	const std::wstring dir = path_join(exe_dir_, L"engines\\" + widen(sec));
	// (the folder of the C version in a distribution of 0.2.0 or before)
	if (k == EngineKind::Nikque18 && !dir_exists(dir) && dir_exists(path_join(exe_dir_, L"engines\\nikque18"))) return path_join(exe_dir_, L"engines\\nikque18");
	return dir;
}

std::wstring App::engine_name() const
{
	return lang::t(kind_ == EngineKind::Newedax ? "engine.newedax" : "engine.nikque");
}

std::string App::book_params() const
{
	std::string s = "base=" + base_ + " stages=" + stages_;
	if (umi_ == UmiMode::Best) s += " umi=best";
	else if (umi_ == UmiMode::Loss) s += " umi=loss x=" + std::to_string(loss_x_) + " y=" + std::to_string(loss_y_);
	else if (umi_ == UmiMode::Range) s += " umi=range lo=" + std::to_string(umi_lo_) + " hi=" + std::to_string(umi_hi_);
	else s += " umi=off";
	if (umi_depth_ != 60 && umi_ != UmiMode::Off) s += " depth=" + std::to_string(umi_depth_);
	// the parts of book moveinfo: the precision stages can be left out (the values of the book come anyway)
	std::string parts;
	if (precision_) parts = "stage";
	if (umi_ != UmiMode::Off) parts += parts.empty() ? "umi" : ",umi";
	return s + " parts=" + parts;
}

void App::send(int role, const std::string &text)
{
	if (text.empty() || !eng_[role].alive) return;
	if (!eng_[role].proc.send(text)) {
		eng_[role].alive = false;
		eng_[role].lost = true;  // (the end of its output comes after: on_engine)
		log(lang::f("log.engine_lost", {lang::t(kRoleNames[role])}));
	}
}

std::wstring App::engine_exe(EngineKind k) const
{
	const char *sec = engine_section(k);
	const std::wstring dir = engine_dir(k);
	const std::string e = ini_.get(sec, "exe", "auto");
	if (!e.empty() && !iequals(e, "auto")) return absolute(dir, e);
	for (const auto &n : engine_exe_names())
		if (file_exists(path_join(dir, n))) return path_join(dir, n);
	return {};
}

std::wstring App::engine_eval(EngineKind k) const
{
	const char *sec = engine_section(k);
	const std::string ev = ini_.get(sec, "eval");
	return ev.empty() ? path_join(engine_dir(k), L"data\\eval.dat") : absolute(engine_dir(k), ev);
}

// エンジンが設定ファイルで開く名前を、作業フォルダー dir 基準の実際の道へ解く。解けない形は空。
static std::optional<std::wstring> resolve_engine_path(const std::wstring &dir, const std::wstring &name)
{
	if (name.empty()) return std::nullopt;
#ifdef _WIN32
	const auto is_drive = [](wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); };
	const auto is_sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
	// ドライブ相対（例: C:sub.ini）はプロセスごとのカレントドライブに依存するため解けない。
	if (name.size() >= 2 && name[1] == L':') {
		if (name.size() >= 3 && is_drive(name[0]) && is_sep(name[2])) return name;
		return std::nullopt;
	}
	// 共有パス（\\host\share や //host/share）はそのまま。
	if (name.size() >= 2 && is_sep(name[0]) && is_sep(name[1])) return name;
	// ドライブの根からの相対（\sub.ini、/sub.ini）は、エンジンと同じく dir のドライブ（または共有）の根へ解く。
	if (is_sep(name[0])) {
		if (dir.size() >= 3 && is_sep(dir[0]) && is_sep(dir[1]) && dir[2] != L'?' && dir[2] != L'.') {
			size_t i = 2;
			while (i < dir.size() && !is_sep(dir[i])) ++i;
			while (i < dir.size() && is_sep(dir[i])) ++i;
			const size_t share_start = i;
			while (i < dir.size() && !is_sep(dir[i])) ++i;
			if (i > share_start) return dir.substr(0, i) + name;
			return std::nullopt;
		}
		const auto root = std::filesystem::path(dir).root_name().wstring();
		if (root.empty()) return std::nullopt;
		return root + name;
	}
	return path_join(dir, name);
#else
	if (is_full_path(name)) return name;
	if (dir.empty()) return name;
	return dir.back() == L'/' ? dir + name : dir + L"/" + name;
#endif
}

// ログ先が book の途中保存・一時ファイルそのものかどうかも調べる。
static bool conflicts_with_book_aux_file(const App &app, const std::wstring &target)
{
	const std::wstring leaf = file_name(target);
	const std::wstring dir_prefix = target.substr(0, target.size() - leaf.size());
	for (size_t dot = leaf.find(L'.'); dot != std::wstring::npos; dot = leaf.find(L'.', dot + 1)) {
		if (dot == 0) continue;
		const std::string suffix = lower(narrow(leaf.substr(dot)));
		if (suffix.starts_with(".tmp.") || suffix.starts_with(".saving.") || suffix.starts_with(".writing") ||
		    suffix.find(".tmp.") != suffix.npos || suffix.starts_with(".store") || suffix == ".mrg" ||
		    suffix.starts_with(".learn") || suffix.starts_with(".play") || suffix.starts_with(".dev") ||
		    suffix.starts_with(".leaf") || suffix.starts_with(".fill") || suffix == ".gam" || suffix == ".dep" ||
		    suffix == ".lexp" || suffix == ".err" || suffix == ".enh" || suffix == ".ext" || suffix == ".exh") {
			if (!app.book_conflict(dir_prefix + leaf.substr(0, dot), true).empty()) return true;
		}
	}
	return false;
}

namespace {

struct EngineSettings {
	EngineKind kind;
	std::vector<std::wstring> inputs, logs;
	std::vector<std::filesystem::path> active;
	// 同じ設定を何度も参照する場合も、より深い位置から読む時だけ上限を調べ直す。
	std::unordered_map<std::filesystem::path, size_t> checked;
};

// edax.ini と config.ini は省略できる。明示した参照はすべて作業フォルダー基準で読む。
// 翻訳が空でも起動を許さない。成功した時だけ値を返さない。
std::optional<std::wstring> settings_error(App &app, const std::wstring &dir, const std::wstring &path,
                                          EngineSettings &settings)
{
	namespace fs = std::filesystem;
	const auto unreadable = [&] { return lang::f("err.settings_read", {path}); };
	const auto depth = settings.active.size();
	if (depth >= 16) return lang::f("err.settings_depth", {path});
#ifdef _WIN32
	const fs::path file(path);
#else
	const fs::path file(narrow(path));
#endif
	std::error_code ec;
	if (!fs::exists(file, ec)) {
		if (ec || fs::symlink_status(file, ec).type() != fs::file_type::not_found) return unreadable();
		if (depth > 0) app.log(lang::f("log.engine_option_file_skip", {path}));
		return {};
	}
	if (!fs::is_regular_file(file, ec)) return unreadable();
	if (auto reason = app.book_conflict(path, true); !reason.empty()) return reason;
	const auto real = fs::canonical(file, ec);
	if (ec) return unreadable();
	for (const auto &ancestor : settings.active) {
		if (fs::equivalent(real, ancestor, ec)) return lang::f("err.settings_cycle", {path});
		if (ec) return unreadable();
	}
	if (auto it = settings.checked.find(real); it != settings.checked.end() && it->second >= depth) return {};
	settings.active.push_back(real);
	std::string text;
	if (!read_file(path, &text) || file_size(path) != text.size()) return unreadable();
#ifdef _WIN32
	// Windows のエンジンはテキストモード（"r"）のため、最初の Ctrl-Z (0x1A) までしか読まない。
	if (const auto eof = text.find('\x1a'); eof != text.npos) text.resize(eof);
#endif
	if (text.find('\0') != text.npos) return unreadable();
	for (size_t at = 0; at < text.size();) {
		const auto end = std::min(text.find('\n', at), text.size());
		auto line = text.substr(at, end - at);
		at = end + 1;
		if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
		for (const auto &[from, to] : {std::pair{"\xe3\x80\x80", ' '}, std::pair{"\xef\xbc\x9d", '='}}) {
			for (size_t i = 0; (i = line.find(from, i)) != line.npos; ++i) line.replace(i, 3, 1, to);
		}
		for (char &c : line) if (c == '\t' || c == '\r' || c == '\v' || c == '\f') c = ' ';
		line = trim(line.substr(0, line.find('#')));
		if (line.empty() || line[0] == '%') continue;
		auto split = line.find('=');
		if (split == line.npos) split = line.rfind(' ');
		std::string key;
		for (char ch : lower(line.substr(0, split))) {
			if (ch == ' ' || ch == '_') ch = '-';
			if (ch != '-' || (!key.empty() && key.back() != '-')) key += ch;
		}
		if (key.ends_with('-')) key.pop_back();
		if (key.starts_with("set-")) key.erase(0, 4);
		const bool include = key == "option-file" || key == "o";
		const bool input = key == "book-file" || key == "eval-file" || key == "game-file" ||
		                   key == "pc-file" || key == "endorder-file";
		if (!include && !input && !key.ends_with("-log-file")) continue;
		if (split == line.npos) continue;
		auto value = trim(line.substr(split + 1));
		if (value.empty()) continue;
		// settings_parse_line はファイル名でも予約語を小文字にする。
		const auto word = lower(value);
		if (word == "auto" || word == "on" || word == "off" || word == "true" || word == "false" ||
		    word == "yes" || word == "no" ||
		    (settings.kind == EngineKind::Nikque18 && (word == "standard" || word == "refit"))) value = word;
		const auto decoded = decode_text(value, engine_code_page());
		if (!decoded) return lang::f("err.settings_path", {path, widen(key)});
		const auto target = resolve_engine_path(dir, *decoded);
		if (!target) return lang::f("err.settings_path", {path, widen(key)});
		if (include) {
			if (auto reason = settings_error(app, dir, *target, settings)) return reason;
		} else if (input) {
			settings.inputs.push_back(*target);
		} else {
			settings.logs.push_back(*target);
		}
	}
	settings.active.pop_back();
	settings.checked[real] = depth;
	return {};
}

}  // namespace

bool App::engine_files_ok(EngineKind k, const JobFiles *files)
{
	const std::wstring exe = engine_exe(k);
	if (exe.empty() || !file_exists(exe)) {
		log(lang::f("log.no_exe", {exe.empty() ? engine_dir(k) : exe}));
		return false;
	}
	// (an engine without its eval file ends at once, saying so without ending the line: nothing of it reaches the log)
	const std::wstring eval = engine_eval(k);
	if (!file_exists(eval)) {
		log(lang::f("log.no_eval", {eval}));
		return false;
	}
	const auto folder = engine_dir(k);
	const auto exe_folder = exe.substr(0, exe.find_last_of(L"\\/"));
	EngineSettings settings{};
	settings.kind = k;
	settings.inputs = {engine_eval(kind_), engine_eval(other_kind()), list_file_, path_join(folder, L"data\\game.ggf"),
	                   path_join(folder, L"data\\eval.dat"), path_join(folder, L"data\\book.dat")};
	if (files) {
		auto &inputs = settings.inputs;
		inputs.insert(inputs.end(), files->direct_reads.begin(), files->direct_reads.end());
		inputs.insert(inputs.end(), files->writes.begin(), files->writes.end());
		for (const auto &read : files->reads) {
			inputs.push_back(read.source);
			inputs.insert(inputs.end(), read.files.begin(), read.files.end());
		}
	}
	for (const auto &path : {path_join(folder, L"edax.ini"), path_join(exe_folder, L"config.ini")}) {
		if (auto reason = settings_error(*this, folder, path, settings)) {
			log(reason->empty() ? L"option-file: " + path : *reason);
			return false;
		}
	}
	// 入力名はログ名より後や別の設定ファイルで指定されることもある。
	for (const auto &target : settings.logs) {
		if (auto reason = book_conflict(target, true, settings.inputs); !reason.empty()) {
			log(reason);
			return false;
		}
		if (engine_aux_conflict(target, false) || conflicts_with_book_aux_file(*this, target)) {
			log(lang::f("log.start_failed", {target, lang::t("err.book_save_conflict")}));
			return false;
		}
	}
	return true;
}

std::optional<std::wstring> App::engine_args(EngineKind k)
{
	const std::wstring eval = engine_eval(k);
	const auto e = engine_arg_path(eval, EngineName::File);
	if (!e) {
		log(lang::f("err.engine_name", {eval}));
		return std::nullopt;
	}
	int n = threads_;
	if (n <= 0) n = cpu_count();
	std::wstring a = L"-q -eval-file \"" + *e + L"\" -n-tasks " + std::to_wstring(n) + L" -level " + std::to_wstring(level_);
	if (hash_bits_ > 0) a += L" -hash-table-size " + std::to_wstring(hash_bits_);
	return a;
}

std::optional<std::wstring> App::nobook_args(const wchar_t *name, bool made) const
{
	// a name the engine cannot keep would be ignored, and the engine would read its own book (data\book.dat)
	const std::wstring path = path_join(temp_dir_, name);
	if (!book_conflict(path, true).empty() || engine_aux_conflict(path, true)) return std::nullopt;
	const auto f = engine_arg_path(path, EngineName::Book);
	if (!f) return std::nullopt;
	// An engine given a file that is not there makes a new book, with the start position searched at its level (a second
	// or more from level 30), and answers nothing until then. The book is not used: any one with the start position
	// alone does (the data\book.dat of the releases of Edax). Not written: the engine makes its own.
	static constexpr unsigned char kStartBook[84] = {
		'X', 'A', 'D', 'E', 'K', 'O', 'O', 'B', 4, 2, 0xdc, 7, 4, 0x14, 7, 0x33, 0x1a, 0, 0x15, 0, 0, 0, 0x18, 0, 0, 0,
		2, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
		0, 0, 0, 0x10, 8, 0, 0, 0, 0, 0, 0, 8, 0x10, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		1, 0, 0x81, 0xff, 0x7f, 0, 0, 0x15, 1, 0x13};
	if (made && !file_exists(path)) write_file(path, std::string_view(reinterpret_cast<const char *>(kStartBook), sizeof kStartBook));
	return L" -book-file \"" + *f + L"\" -book-usage off";
}

int App::new_id()
{
	next_id_ = next_request_id(next_id_, [this](int id) {
		if (requests_.count(id) || stopped_.count(id)) return true;
		for (const int x : {marker_id_, hint_end_id_, cmp_marker_id_, cmp_end_id_, com_marker_id_, learn_end_id_, tool_end_id_, load_wait_.end_id,
		                    eng_[0].ping_id, eng_[1].ping_id, eng_[0].probe_id})
			if (x == id) return true;
		return false;
	});
	return next_id_;
}

void App::discard_book_preview(int id)
{
	const auto it = requests_.find(id);
	if (it == requests_.end() || it->second.previous_book_moves.empty()) return;
	const auto &req = it->second;
	PosInfo *info = cache_.peek(position_of(req.pos));
	if (!info || info->book_preview_id != id) return;
	for (size_t i = 0; i < info->moves.size(); ++i)
		static_cast<BookMoveEval &>(info->moves[i]) = req.previous_book_moves[i];
	info->book_begun = req.previous_book_begun;
	info->in_book = req.previous_in_book;
	info->book_preview_id = 0;
}

void App::forget_main_requests()
{
	if (list_book_id_) delete_file(book_lines_file(list_book_id_));  // (its answer will not come)
	load_wait_ = LoadWait{};  // (a file loaded by the engine closed: the learning is not gone on with)
	for (const auto &[id, req] : requests_) discard_book_preview(id);
	requests_.clear();
	stopped_.clear();
	book_id_ = values_id_ = count_id_ = levels_id_ = best_id_ = graph_id_ = missing_id_ = findline_id_ = list_book_id_ = 0;
	missing_ = MissingList{};
	stages_held_ = false;
	cancel_reduce(nullptr);  // the count of book reduce goes with them (its answer may have come: it is for that book)
	book_peek_.stop();
}

void App::cancel_reduce(std::string *out)
{
	++reduce_epoch_;
	if (reduce_.state == ReduceJob::None) return;
	if (reduce_.id) {  // still counted
		if (out) stop_request(*out, reduce_.id);
		reduce_.id = 0;
		if (hwnd_) post(WM_REDUCE);  // (a script waits no longer)
	}
	reduce_.state = ReduceJob::Stopped;  // (an answer that has come is not taken: WM_REDUCE is on its way)
}

std::string line_commands(const Position &start, const std::string &moves)
{
	std::string out = "setboard " + start.to_board_string() + "\n";
	if (!moves.empty()) out += "play " + moves + "\n";
	return out;
}

std::string App::moves_to_cursor() const
{
	std::string s;
	for (int i = 0; i < game_.cursor(); ++i) s += square_name(game_.moves()[i]);
	return s;
}

void App::board_to(int role, std::string &out, const Position &p)
{
	const PosKey key = key_of(p);
	if (eng_[role].board == key) return;
	out += "setboard " + p.to_board_string() + "\n";
	eng_[role].board = key;
}

int App::ask_main(std::string &out, const Position &p, Request::Kind kind, const char *command, const std::string &args,
                  const std::string &params)
{
	board_to(0, out, p);
	const int id = new_id();
	out += std::string(command) + " id=" + std::to_string(id) + (args.empty() ? "" : " " + args) + "\n";
	requests_[id] = {kind, key_of(p), params};
	return id;
}

void App::stop_request(std::string &out, int &id)
{
	if (!id) return;
	out += "stop id=" + std::to_string(id) + "\n";
	discard_book_preview(id);
	requests_.erase(id);
	stopped_.insert(id);  // until its "@end" or "@cancel"
	id = 0;
}

std::string App::stop_main_analyses()
{
	std::string out;
	if (missing_id_) missing_.asked = false;  // asked again
	for (int *id : {&book_id_, &values_id_, &count_id_, &levels_id_, &best_id_, &graph_id_, &missing_id_}) stop_request(out, *id);
	return out;
}

void App::start_engines()
{
	const std::wstring dir = engine_dir();
	const std::wstring exe = engine_exe();
	const std::wstring book = book_file();

	if (!engine_files_ok(kind_)) return;
	const auto common = engine_args();
	if (!common) return;
	bool main_ok = true;
	// a book name the engine does not keep is ignored by it, and its own book (data\book.dat) is read instead
	const auto book_arg = engine_arg_path(book, EngineName::Book);
	eng_[0].error.clear();
		if (!eng_[0].proc.running()) {
		eng_[0].error = book_conflict(book);
		if (eng_[0].error.empty() && engine_aux_conflict(book, true)) eng_[0].error = lang::t("err.book_save_conflict");
	}
	if (!eng_[0].error.empty()) {
		log(eng_[0].error);
		message(eng_[0].error, MB_ICONWARNING);
		main_ok = false;
	} else if (!book_arg && !eng_[0].proc.running()) {
		eng_[0].error = lang::f("err.book_name", {book});
		log(eng_[0].error);
		main_ok = false;
	}
	// (not while the main engine runs: it may be saving the book, and a handle on the file makes its replacing fail)
	if (main_ok && kind_ == EngineKind::Nikque18 && !eng_[0].proc.running()) {
		// nikque.18 cannot read the book form 2 of newedax ("NEDXBOOK")
		if (FILE *f = open_file(book, L"rb")) {
			char head[8] = {};
			const size_t got = fread(head, 1, 8, f);
			fclose(f);
			if (got == 8 && std::string_view(head, 8) == "NEDXBOOK") {
				message(lang::t("err.book_form2"), MB_ICONWARNING);
				main_ok = false;
			}
		}
	}
	for (int role = 0; role < 2; ++role) {
		EngineSlot &s = eng_[role];
		if (s.proc.running()) continue;
		if (role == 0 && !main_ok) continue;
		if (role == 1 && !search_engine_) continue;
		std::wstring args = *common;
		if (role == 0) {
			args += L" -book-file \"" + *book_arg + L"\"";
		} else if (const auto nb = nobook_args(L"nobook.dat")) {
			args += *nb;
		} else {
			log(lang::f("err.engine_name", {temp_dir_}));
			continue;
		}
		std::wstring err;
		++s.generation;
		s.lost = false;
		s.alive = s.proc.start(exe, args, dir, hwnd_, WM_ENGINE, engine_tag(role, s.generation), &err);
		s.loaded = false;
		s.board.reset();
		s.open.clear();
		s.book_arg = role == 0 ? *book_arg : std::wstring();
		s.book_changed = false;
		if (role == 0) {
			book_bytes_.reset();
			if (const auto n = file_size(book)) book_bytes_ = *n;
		}
		engine_level_[role] = level_;
		if (!s.alive) {
			log(lang::f("log.start_failed", {exe, err}));
			continue;
		}
		s.old = false;
		s.exports = false;
		s.probe_id = 0;
		if (role == 0) {
			// first: an engine with the book analyses answers "@cancel id=<n> state=none" at once, before the version;
			// an engine without them reads a "stop" with nothing to drop yet
			s.probe_id = new_id();
			send(0, "stop id=" + std::to_string(s.probe_id) + "\n");
			book_peek_.start(book, hwnd_, WM_BOOK_PEEK, ++book_peek_generation_);
		}
		send(role, "mode 3\n");
		if (role == 1 && decimals_) send_decimals(role);
		if (role == 0) {  // the settings of book learning (those changed while the last engine learned too)
			learn_options_sent_ = 0;
			send_learn_options();
			learn_options_waiting_ = false;
		}
		s.version.clear();
		s.ping_id = 0;
		s.ping_sent = std::chrono::steady_clock::now();
		if (role == 0) send(0, "version\n");
		log(lang::f("log.engine_started", {lang::t(role ? "engine.search" : "engine.main"), exe,
		                                   role == 0 ? book : lang::t("log.no_book")}));
	}
	if (!eng_[0].alive) forget_main_requests();
	if (!eng_[1].alive) hint_busy_ = false;
}

// The decimals of the scores are a setting of Heath (-score-decimals, off at first): nikque does not know it. A Heath
// without it (up to heath.24) says so in a line of the log, and its values stay whole.
void App::send_decimals(int role)
{
	if ((role == 4 ? other_kind() : kind_) == EngineKind::Newedax) send(role, decimals_ ? "score-decimals on\n" : "score-decimals off\n");
}

void App::set_decimals(bool on)
{
	decimals_ = on;
	update_menu();
	// the search in progress stops first (the rest of its lines would come without the decimals), and the positions
	// searched without them are searched again
	if (on) {
		if (hint_busy_) stop_search(1);
		if (cmp_busy_) stop_search(4);
		cache_.clear_search();
	}
	for (const int role : {1, 4})
		if (eng_[role].alive) send_decimals(role);
	if (on) request_analysis();
	invalidate();
}

// After a command that may change the book the main engine saves it as it ends ("quit"): it writes the whole book to
// another file, then puts it in the place of the book file (a book of hundreds of millions of positions is tens of GB:
// minutes on a slow drive). It is then not ended: its end is looked for by a timer, the window answering meanwhile (the
// log and the log row say so), and `then` is done after it (end_save). Else it is ended 2 seconds after "quit", as the
// other engines, and `then` is done at once. A learning in progress reads "quit" only after its end: it is not waited
// for. Closed while it saves (the window closed after another book was asked): `then` in the place of what was asked.
// Its requests and its learning go at once.
void App::close_main_engine(std::function<void()> then)
{
	EngineSlot &s = eng_[0];
	if (book_saving_) {
		after_save_ = std::move(then);
		return;
	}
	const bool save = s.alive && s.book_changed && !learning_;
	if (save) s.proc.quit();
	else s.proc.close(learning_ ? 0 : 2000);
	s.alive = s.lost = false;
	s.board.reset();
	forget_main_requests();
	const int job = std::exchange(learn_end_id_, 0);
	if (learning_) finish_moves(0, false, job);  // (closed in the middle of a job)
	learning_ = false;
	if (!save) {
		cleanup_read_temps(0);  // (engine has already closed: read-only copies can be removed now)
		s.book_changed = false;
		if (then) then();
		return;
	}
	book_saving_ = true;
	save_error_line_ = false;
	save_said_ = -1;
	save_t0_ = std::chrono::steady_clock::now();
	save_shown_s_ = -1;
	after_save_ = std::move(then);
	log(lang::t("log.engine_saving"));
	set_timer(kTimerSave, 250);
	update_menu();
	invalidate();
}

void App::watch_save()
{
	if (!book_saving_) {
		kill_timer(kTimerSave);
		return;
	}
	if (!eng_[0].proc.exited()) {
		const long long sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - save_t0_).count();
		if (sec != save_shown_s_) {  // (the time in the log row)
			save_shown_s_ = sec;
			invalidate();
		}
		return;
	}
	// a box or a small window open on the window (it is disabled then: the question of ask_cut_save too): after it
	if (hwnd_ && !window_enabled()) return;
	end_save(false);
}

void App::end_save(bool cut)
{
	kill_timer(kTimerSave);
	EngineSlot &s = eng_[0];
	// its last lines first (the save said by the engine, or why it could not save), which close() would drop: it has
	// read them all when it has ended (exited)
	if (!cut) on_engine(engine_tag(0, s.generation), false);
	const std::optional<int> code = cut ? std::nullopt : s.proc.exit_code();
	s.proc.close(0);  // (it has ended, else it is ended now)
	cleanup_read_temps(0);
	s.book_changed = false;
	book_saving_ = false;
	// saved: said so ("@save ok=1"), or else no ERROR line and the usual end (Edax says nothing of a save that went well)
	std::wstring why;
	if (save_said_ == 0) why = L"@save ok=0";
	else if (save_said_ != 1 && save_error_line_) why = L"ERROR";
	else if (save_said_ != 1 && code && *code != 0) why = lang::f("log.engine_exit_code", {std::to_wstring(*code)});
	const bool failed = !cut && !why.empty();
	book_save_failed_ = cut || failed;
	const auto sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - save_t0_).count();
	if (failed) {
		// the jobs waiting for it do not go on: the queue of learning, the script
		queue_running_ = false;
		const bool script = !script_.empty() || script_wait_ != ScriptWait::None;
		if (script) {
			script_.clear();
			script_wait_ = ScriptWait::None;
			kill_timer(kTimerScript);
		}
		const std::wstring text = lang::f("log.engine_save_failed", {why});
		log(text);
		if (!script && !script_quit_) message(text, MB_ICONWARNING);
	} else {
		log(cut ? lang::t("log.engine_save_cut") : lang::f("log.engine_saved", {std::to_wstring(sec / 60), std::to_wstring(sec % 60)}));
	}
	update_menu();
	invalidate();
	if (script_wait_ != ScriptWait::Engine) schedule_script();
	std::function<void()> then = std::move(after_save_);
	after_save_ = nullptr;
	if (then) then();
}

void App::ask_cut_save()
{
	if (!book_saving_ || (hwnd_ && !window_enabled())) return;  // (the question, or another box, is open)
	const auto sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - save_t0_).count();
	const int r = message(lang::f("ask.cut_save", {std::to_wstring(sec / 60), std::to_wstring(sec % 60)}),
	                      MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
	if (!book_saving_) return;
	if (eng_[0].proc.exited()) end_save(false);  // (it has ended while asked: the book is saved)
	else if (r == IDYES) end_save(true);
}

bool App::refuse_while_saving()
{
	if (!book_saving_) return false;
	message(lang::t("save.busy"), MB_ICONINFORMATION);
	return true;
}

void App::stop_engines(std::function<void()> then)
{
	book_peek_.stop();  // (the main engine saves its book as it ends: the file is not open then)
	// all are told to end first, so that they end side by side (the 2 seconds each has are counted from here);
	// a main engine that is learning is not told to quit first (if it finished meanwhile it would start saving its book,
	// only to be killed by close_main_engine)
	const auto t0 = std::chrono::steady_clock::now();
	for (int role = 0; role < 5; ++role)
		if (role != 0 || !learning_) eng_[role].proc.quit();
	for (int role = 1; role < 5; ++role) {
		EngineSlot &s = eng_[role];
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		s.proc.close(static_cast<unsigned>(std::max<long long>(0, 2000 - ms)));
		s.alive = s.lost = false;
		s.board.reset();
	}
	hint_busy_ = hint_accept_ = hint_background_ = false;
	const int tool_job = std::exchange(tool_end_id_, 0);
	if (tool_busy_) finish_moves(2, false, tool_job);
	cleanup_read_temps(2);
	tool_busy_ = false;
	com_thinking_ = com_pondering_ = com_waiting_book_ = com_accept_ = false;
	com_book_move_ = kNoMove;
	cmp_busy_ = cmp_accept_ = false;
	if (!temp_dir_.empty()) {
		delete_file(path_join(temp_dir_, L"nobook.dat"));
		delete_file(path_join(temp_dir_, L"nobook-tool.dat"));
	}
	close_main_engine(std::move(then));  // (last: what was asked is done after it)
}

bool App::refuse_while_book_busy()
{
	if (refuse_while_saving()) return true;
	if (!learning_ && !load_wait_.end_id) return false;
	message(lang::t("learn.busy"), MB_ICONINFORMATION);
	return true;
}

void App::restart_engines()
{
	// (a learning command takes no input to stop: the engine would be closed in the middle of it)
	if (refuse_while_book_busy()) return;
	build_menu();
	cache_.clear_book();
	cache_.clear_search();
	invalidate();
	stop_engines([this] {
		start_engines();
		if (script_wait_ == ScriptWait::Engine) {
			if (!eng_[0].alive) stop_waiting_script(ScriptWait::Engine);
			else {
				script_wait_ = ScriptWait::None;
				schedule_script();
			}
		}
		if (compare_) set_compare(true);  // the other engine of the kind chosen now
		position_changed();
	});
}

// With the precision stages the engine writes the rows of the book moves when their stages are known, at the end of an
// answer that may take minutes (and the end of an answer with the umigame numbers may be as far). The values are asked
// by themselves, before all the rest: the analyses are done one after the other, and an answer of nothing else is
// there at once.
void App::ask_book_values(std::string &out, const Position &p)
{
	values_id_ = ask_main(out, p, Request::Values, "book moveinfo", "parts=");
}

std::optional<Position> App::next_values()
{
	if (tab_ == Tab::Tree && !panel_hidden_)
		if (const auto p = tree_next_wanted(true)) return p;
	for (int i = 0; i <= game_.size(); ++i) {
		const Position &p = game_.at(i);
		if (p.game_over() || p.must_pass()) continue;
		const PosInfo *info = cache_.peek(p);
		if (!info || (!info->values_done && !info->book_failed)) return p;
	}
	return std::nullopt;
}

// The engine reads its book, learns, or has a long job to do that moving the position does not stop (the analyses are
// done one after the other): nothing is asked behind it, and the book file is looked up meanwhile (not while a command
// that may replace the file runs: see start_learning_at).
bool App::book_held() const
{
	if (!eng_[0].loaded || learning_ || load_wait_.end_id) return true;  // (reading a book: no other command meanwhile)
	for (const auto &[id, r] : requests_) {
		if (r.kind == Request::FindLine || r.kind == Request::ListBook || r.kind == Request::ListBookAdd ||
		    r.kind == Request::BestExport || r.kind == Request::ReduceCount)
			return true;
	}
	return false;
}

// The book analyses of the other positions of the game, for the points of the graph: one at a time and only
// while the position shown has nothing waiting, so that it is never kept waiting by them. The values of all the
// positions (and of the open nodes of the tree) go before everything else.
void App::pump_graph()
{
	if (!eng_[0].alive || book_held() || !use_book_ || !show_eval_ || values_id_) return;
	if (!background_paused_ && values_apart()) {
		if (const auto p = next_values()) {
			std::string out = stop_main_analyses();
			stages_held_ = true;
			ask_book_values(out, *p);
			send(0, out);
			return;
		}
	}
	if (stages_held_) {
		stages_held_ = false;
		request_analysis();
		return;
	}
	if (graph_id_ || book_id_ || background_paused_) return;
	const std::string params = book_params();
	auto ask = [&](const Position &p) {
		std::string out;
		graph_id_ = ask_main(out, p, Request::Graph, "book moveinfo", params, params);
		send(0, out);
	};
	// the nodes of the tree first while it is shown
	if (tab_ == Tab::Tree && !panel_hidden_) {
		if (const auto p = tree_next_wanted()) {
			ask(*p);
			return;
		}
	}
	for (int i = 0; i <= game_.size(); ++i) {
		const Position &p = game_.at(i);
		if (p.game_over() || p.must_pass()) continue;
		PosInfo &info = cache_.get(p);
		if (info.book_params != params) discard_book_preview(info.book_preview_id);
		info.set_book_params(params);
		if (info.book_done || info.book_failed) continue;
		ask(p);
		return;
	}
}

// The engine reads no command while it reads its book, and may take minutes: the book file is looked up meanwhile, for
// the position shown and then for the positions of the game (the points of the graph).
void App::request_book_peek()
{
	if (!book_peek_.running() || !use_book_ || !show_eval_) return;
	std::vector<Position> wanted;
	auto add = [&](const Position &p) {
		if (p.game_over()) return;
		const PosInfo *info = cache_.peek(p);
		if (info && (info->book_peeked || info->values_done)) return;
		if (std::find(wanted.begin(), wanted.end(), p) == wanted.end()) wanted.push_back(p);
	};
	add(game_.now());
	for (int i = 0; i <= game_.size(); ++i)
		if (!game_.at(i).must_pass()) add(game_.at(i));
	book_peek_.ask(std::move(wanted));
}

void App::book_peek_answers()
{
	std::vector<BookPeekAnswer> answers;
	book_peek_.take(answers);
	if (!book_held()) return;  // the engine answers now
	bool changed = false;
	for (const BookPeekAnswer &a : answers) {
		if (a.generation != book_peek_generation_) continue;
		PosInfo &info = cache_.get(a.pos);
		info.book_peeked = true;
		info.in_book = a.in_book;
		for (const BookPeekMove &e : a.moves) {
			MoveEval *m = info.find(e.sq);
			if (!m) continue;
			m->in_book = e.in_book;
			m->leaf = e.leaf;
			if (e.in_book) {
				m->book_value = e.value;
				m->book_level = e.level;
				m->lines = e.lines;
			} else if (e.leaf) {
				m->leaf_value = e.value;
				m->leaf_level = e.level;
			}
		}
		changed = true;
	}
	if (changed) invalidate();
}

void App::request_analysis()
{
	const Position &p = game_.now();
	const PosKey key = key_of(p);
	const bool want = show_eval_ && !p.game_over();

	// ---- main engine: the book analyses of the position
	if (eng_[0].alive && book_held()) {
		if (eng_[0].loaded) {
			if (!learning_) send(0, stop_main_analyses());
			// (lookups that found the file unusable are not started again: it is the same file until the engine answers)
			if (!book_peek_.started() && !(learning_ && learn_replaces_book_))
				book_peek_.start(book_file(), hwnd_, WM_BOOK_PEEK, ++book_peek_generation_);
		}
		request_book_peek();
	} else if (eng_[0].alive) {
		book_peek_.stop();
		std::string out;
		auto cancel = [&](int &id, bool keep) {
			if (!keep) stop_request(out, id);
		};
		const bool book_on = want && use_book_;
		auto same = [&](int id) { return requests_.count(id) && requests_[id].pos == key; };
		PosInfo *info = book_on ? &cache_.get(p) : nullptr;
		const std::string params = book_params();
		if (info && info->book_params != params) discard_book_preview(info->book_preview_id);
		const bool params_changed = info && info->set_book_params(params);
		cancel(book_id_, book_on && same(book_id_) && !params_changed);
		cancel(values_id_, book_on && same(values_id_));
		const bool ask_values = info && values_apart() && !info->values_done && !info->book_failed && !values_id_;
		// the rest is asked when the values are there: of the position shown, of the game and of the tree
		const bool wait_values = info && values_apart() && (ask_values || values_id_ || (!background_paused_ && next_values()));
		info = book_on ? &cache_.get(p) : nullptr;  // (the lookup of the nodes of the tree may make room)
		// a point of the graph asked with other book settings is of no use any more; the position shown goes first:
		// a point of the graph for it becomes its request (unless it would hold the values back), one for another
		// position waits while it is not known (the analyses of the engine are done one after the other)
		const auto graph = requests_.find(graph_id_);
		const bool graph_ok = graph != requests_.end() && graph->second.params == params;
		if (graph_ok && info && !info->book_done && !info->book_failed && !book_id_ && graph->second.pos == key && !wait_values) {
			graph->second.kind = Request::Book;
			book_id_ = graph_id_;
			graph_id_ = 0;
		}
		cancel(graph_id_, graph_ok && !(info && !info->book_done));
		cancel(count_id_, book_on && count_ && same(count_id_));
		cancel(levels_id_, book_on && tab_ == Tab::Book && same(levels_id_));
		cancel(best_id_, book_on && tab_ == Tab::Book && same(best_id_));
		if (info) {
			if (missing_id_ && !same(missing_id_)) {  // (it may take long; asked again by the tab that shows it)
				missing_.asked = false;
				stop_request(out, missing_id_);
			}
			if (ask_values) ask_book_values(out, p);
			if (wait_values) {
				stages_held_ = true;
			} else {
				if (!info->book_done && !info->book_failed && !book_id_)
					book_id_ = ask_main(out, p, Request::Book, "book moveinfo", params, params);
				if (count_ && !info->count_done && !count_id_)
					count_id_ = ask_main(out, p, Request::Count, "book moveinfo", "parts=count");
				if (tab_ == Tab::Book && !info->levels_done && !levels_id_)
					levels_id_ = ask_main(out, p, Request::Levels, "book levels");
				if (tab_ == Tab::Book && !info->best_done && !best_id_)
					best_id_ = ask_main(out, p, Request::Best, "book bestlines");  // loss 0: the best moves only
				request_missing(out, p);
			}
		}
		send(0, out);
		pump_graph();
	}

	// ---- search engine: the values of all the moves (hint)
	if (eng_[1].alive) {
		PosInfo *info = want ? &cache_.get(p) : nullptr;
		const bool need = info && !(info->search_done && info->search_level == level_);
		if (!need) {
			// a search of another position is stopped, unless it is the background work on the game
			const bool keep = hint_background_ && (backward_ || forward_) && show_eval_ && !background_paused_;
			if (hint_busy_ && !keep) {
				if constexpr (measure::kOn) measure::trace("STOP shown=" + p.to_board_string());
				stop_search(1);
			}
			pump_search();
		} else if (!(hint_busy_ && hint_pos_ == key && hint_level_ == level_)) {
			send_hint(p, false);
		} else {
			hint_background_ = false;  // the background search reached the position shown
		}
	}
	compare_request();
}

// Edax drops the commands it has not read yet when it reads "stop" (not "stop id=", a book analysis): the
// position and the level sent before it may never have been set, so they are sent again after it.
void App::forget_engine_state(int role)
{
	eng_[role].board.reset();
	engine_level_[role] = -1;
}

void App::stop_search(int role)
{
	send(role, "stop\n");
	forget_engine_state(role);
	if (role == 1) hint_busy_ = hint_accept_ = false;
	else cmp_busy_ = cmp_accept_ = false;
}

void App::send_hint(const Position &p, bool background)
{
	const PosKey key = key_of(p);
	std::string out;
	if (hint_busy_) {
		out += "stop\n";  // the commands sent after it are kept
		forget_engine_state(1);
	}
	if (engine_level_[1] != level_) {
		out += "level " + std::to_string(level_) + "\n";
		engine_level_[1] = level_;
	}
	PosInfo &info = cache_.get(p);
	if (info.search_level != level_) info.reset_search();
	board_to(1, out, p);
	// Markers around the hint. "echo M<n>" is answered by the engine's main loop (a warning line naming
	// "M<n>"), in order with the lines of the hint: the first comes after every line of the search stopped
	// above, the second when the hint has ended. (An answer of the book analyses comes from another thread
	// and may come before or after the lines of the hint.)
	marker_id_ = new_id();
	out += "echo M" + std::to_string(marker_id_) + "\n";
	out += "hint 60\n";
	hint_end_id_ = new_id();
	out += "echo M" + std::to_string(hint_end_id_) + "\n";
	hint_busy_ = true;
	hint_accept_ = false;
	hint_background_ = background;
	hint_pos_ = key;
	hint_level_ = level_;
	if constexpr (measure::kOn)
		measure::trace("SEND " + p.to_board_string() + " bg=" + std::to_string(background) + " M" + std::to_string(marker_id_) + " end=M" + std::to_string(hint_end_id_));
	send(1, out);
}

// The positions of the game are searched while the search engine has nothing else to do, from the end backward
// (their values go back to the moves before them: backward analysis) or from the start forward; they fill the graph.
void App::pump_search()
{
	if (!eng_[1].alive || hint_busy_ || !(backward_ || forward_) || !show_eval_ || background_paused_) return;
	const int n = game_.size();
	for (int k = 0; k <= n; ++k) {
		const Position &p = game_.at(forward_ ? k : n - k);
		if (p.game_over() || p.must_pass()) continue;
		const PosInfo *info = cache_.peek(p);
		if (info && info->search_done && info->search_level == level_) continue;
		send_hint(p, true);
		return;
	}
}

void App::eval_mismatch(int role)
{
	const std::wstring text = lang::f("log.eval_mismatch", {lang::t(kRoleNames[role])});
	log(text);
	set_status(text);
	if (eval_warned_) return;
	eval_warned_ = true;
	eval_warned_role_ = role;
	if (hwnd_) post(WM_EVAL_WARN);  // (a message box is not shown while the lines of the engine are read)
}

void App::eval_mismatch_box()
{
	if (!script_.empty() || script_wait_ != ScriptWait::None) return;  // (a box would stop the script)
	message(lang::f("warn.eval_mismatch", {lang::t(kRoleNames[eval_warned_role_])}), MB_ICONWARNING);
}

void App::on_engine(WPARAM tag, LPARAM event)
{
	const int role = static_cast<int>(tag & 7);
	// 比較側への書き込みに失敗しても、出力に終了印が届くことがある。
	const bool ended = event == 1 || (event == 2 && role != 4);
	if (role > 4) return;
	EngineSlot &s = eng_[role];
	if (static_cast<unsigned>(tag >> 3) != s.generation) return;  // from a process closed before
	// A learning gives up to thousands of lines a second. Those that come while the progress read last waits for the
	// screen are read together after it (frame_came); the engine gives no other message until its lines are taken.
	if (role == 0 && !ended && learning_ && log_frame_waits_) {
		lines_wait_ = true;
		return;
	}
	if (event == 2) {
		if (!s.alive) return;
		log(lang::f("log.engine_lost", {lang::t(kRoleNames[role])}));
		if (role == 0 || role == 2) job_error(role);
	}
	std::vector<std::string> lines;
	s.proc.take_lines(lines);
	if (role == 0) unmix_lines(lines, s.open);
	// newedax.13 (and later) with an eval file not made for it: it goes on, but its evaluation is wrong (said after
	// the lines are taken, so that it comes after the engine's own line in the log and stays in the status line)
	struct AtEnd {
		App *app = nullptr;
		int role = 0;
		~AtEnd()
		{
			if (app) app->eval_mismatch(role);
		}
	} eval_note;
	for (const std::string &line : lines)
		if (line.starts_with("WARNING") && line.find("has no weights for the extra groups") != std::string::npos) eval_note = {this, role};
	const bool held = role == 0 && book_held();
	bool changed = false, ask_missing = false, book_read = false;
	const PosKey here = key_of(game_.now());
	auto loaded_now = [&] {
		if (s.loaded) return;
		s.loaded = true;
		book_read = changed = true;
		measure::engine_answer(0);
	};

	if (role == 2) {
		for (const std::string &line : lines)
			if (!line.empty()) tool_line(line);
		if (ended && (s.alive || s.lost)) {
			s.alive = s.lost = false;
			if (tool_busy_) tool_ended(true);
		}
		return;
	}
	if (role == 3 || role == 4) {  // the play engine, the compare engine
		for (const std::string &line : lines) {
			if (line.empty()) continue;
			if (role == 3) play_line(line);
			else compare_line(line);
		}
		if (ended && (s.alive || s.lost)) {
			s.alive = s.lost = false;
			log(lang::f("log.engine_ended", {lang::t(role == 3 ? "engine.play" : "engine.compare")}));
			if (role == 3) com_thinking_ = com_pondering_ = com_accept_ = false;
			else {
				const bool pending = cmp_busy_ && script_wait_ == ScriptWait::Analysis && script_waiting();
				set_compare(false);
				if (pending) stop_waiting_script(ScriptWait::Analysis);
			}
		}
		script_look();
		return;
	}
	for (const std::string &line : lines) {
		if (line.empty()) continue;
		if (role == 0 && line.starts_with("@save") && (line.size() == 5 || line[5] == ' ')) {
			// the result of a save of the book: "@save ok=1 file=..." (ok=0: not saved, the file is as it was)
			const bool ok = Fields(line).num("ok").value_or(0) != 0;
			if (!ok && learning_) job_error(0);
			if (book_saving_) save_said_ = ok ? 1 : 0;
			else if (!ok) log(lang::t("engine.main") + L": " + engine_text(line));
			continue;
		}
		if (role == 0 && line.starts_with("@load") && (line.size() == 5 || line[5] == ' ')) {
			// the answer of "book load": "@load ok=1 file=..." (ok=0: not loaded, the book stays as it was)
			const bool ok = Fields(line).num("ok").value_or(0) != 0;
			if (load_wait_.end_id) load_wait_.said = ok ? 1 : 0;
			else if (!ok) log(lang::t("engine.main") + L": " + engine_text(line));
			continue;
		}
		if (role == 0 && load_wait_.end_id && (line.starts_with("ERROR") || line.starts_with("FATAL ERROR") ||
		    (line.starts_with("WARNING: Book ") && line.ends_with(" was not loaded; current book retained")))) load_wait_.error = true;
		// (an ERROR line while the engine saves its book as it ends: the save failed; the line goes to the log below)
		if (role == 0 && book_saving_ && (line.starts_with("ERROR") || line.starts_with("FATAL ERROR"))) save_error_line_ = true;
		if (line[0] == '@') {
			const Fields f(line);
			const int id = static_cast<int>(f.num("id").value_or(-1));
			if (role == 1) continue;  // the search engine is asked no book analysis
			if (s.probe_id && id == s.probe_id) {
				s.probe_id = 0;  // the book analyses are known
				if (f.num("export").value_or(0) != 0) s.exports = true;  // and book deviate ... export
				loaded_now();
				continue;
			}
			loaded_now();
			if (f.kind() == "error") {
				if (id > 0 && id == reduce_.id && f.num("damaged").value_or(0)) reduce_.damaged = true;
				log(lang::t("engine.main") + L": " + engine_text(line));
				continue;
			}
			const bool last = f.kind() == "end" || f.kind() == "cancel";  // the last line of an answer
			auto it = requests_.find(id);
			if (it == requests_.end()) {  // stopped before
				if (last) stopped_.erase(id);
				continue;
			}
			const bool done = f.kind() == "end";  // (the last line of an answer that has come to its end)
			const auto kind = it->second.kind;
			const bool book_result = kind == Request::Book || kind == Request::Graph || kind == Request::Values;
			if (book_result && !last) {
				if (f.kind() != "begin" && f.kind() != "move") continue;
				auto &req = it->second;
				PosInfo &info = cache_.get(position_of(req.pos));
				if (kind != Request::Values && req.params != info.book_params) continue;
				req.book_lines.push_back(line);
				if (info.book_preview_id != 0 && info.book_preview_id != id) continue;
				if (info.book_preview_id == 0) {
					info.book_preview_id = id;
					req.previous_book_moves.assign(info.moves.begin(), info.moves.end());
					req.previous_book_begun = info.book_begun;
					req.previous_in_book = info.in_book;
				}
				if (f.kind() == "begin") {
					info.book_begun = true;
					info.in_book = f.num("book").value_or(0) == 1;
				} else {
					apply_move_line(info, f);
				}
				changed = true;
				continue;
			}
			if (book_result && last) discard_book_preview(id);
			Request req = last ? std::move(it->second) : it->second;
			if (req.kind == Request::FindLine) {
				if (last) requests_.erase(it);  // first: the answer may change the requests
				findline_answer(f, last);
				continue;
			}
			if (req.kind == Request::ReduceCount) {
				if (last) {
					requests_.erase(it);
					reduce_answer(f, done);
				}
				continue;
			}
			if (req.kind == Request::Missing) {
				if (f.kind() == "line" && id == missing_id_) {
					if (auto ml = parse_missing_line(f)) missing_.lines.push_back(std::move(*ml));
				} else if (last) {
					if (id == missing_id_) {
						missing_id_ = 0;
						if (done) {
							missing_.done = true;
							missing_.count = static_cast<int>(f.num("count").value_or(0));
							missing_.stage = static_cast<int>(f.num("stage").value_or(-1));
						} else {
							missing_.asked = false;  // asked again
						}
					}
					requests_.erase(it);
				}
				changed = true;
				continue;
			}
			if (req.kind == Request::ListBook || req.kind == Request::ListBookAdd) {
				if (last) {
					requests_.erase(it);
					// (only the answer of the lines asked last: an answer of one asked before writes the same file)
					if (id == list_book_id_) {
						list_book_written(req.kind == Request::ListBookAdd, done && !f.num("error").value_or(0),
						                  f.num("lines") == 0 && f.num("written") == 0);
						update_menu();
					} else {
						delete_file(book_lines_file(id));
					}
				}
				continue;
			}
			if (req.kind == Request::BestExport) {
				if (last) {
					const long long written = f.num("written").value_or(0);
					if (!done || f.num("error").value_or(0))
						log(lang::f("best.export_failed", {best_file_}));
					else if (written == 0 && !file_exists(best_file_))  // (newedax makes no file without a line)
						log(lang::f("best.none", {best_file_}));
					else
						log(lang::f("best.written", {std::to_wstring(written), best_file_,
						                             std::to_wstring(f.num("lines").value_or(0)),
						                             std::to_wstring(f.num("incomplete_ends").value_or(0))}));
					requests_.erase(it);
				}
				continue;
			}
			PosInfo &info = cache_.get(position_of(req.pos));
			if constexpr (measure::kOn)
				measure::trace("BOOK " + position_of(req.pos).to_board_string() + " | " + line);
			if ((req.kind == Request::Book || req.kind == Request::Graph) && req.params != info.book_params) {
				// asked with other book settings (changed since): nothing of it is kept
				if (last) {
					if (book_id_ == id) book_id_ = 0;
					if (graph_id_ == id) graph_id_ = 0;
					requests_.erase(it);
				}
				continue;
			}
			if (f.kind() == "begin") {
				info.book_begun = true;
				info.in_book = f.num("book").value_or(0) == 1;
			} else if (f.kind() == "move") {
				apply_move_line(info, f);
			} else if (f.kind() == "level") {
				info.levels.emplace_back(static_cast<int>(f.num("level").value_or(0)), f.num("count").value_or(0));
			} else if (last) {
				// an answer that ended with an error is not done: what it gave is not taken as the analysis, and the
				// position is not asked again by itself (book_failed)
				const bool error = done && f.num("error").value_or(0);
				const bool ok = done && !error;
				if (ok && book_result) {
					if (info.book_preview_id) discard_book_preview(info.book_preview_id);
					for (const auto &book_line : req.book_lines) {
						const Fields part(book_line);
						if (part.kind() == "begin") {
							info.book_begun = true;
							info.in_book = part.num("book").value_or(0) == 1;
						} else {
							apply_move_line(info, part);
						}
					}
				}
				if (error) log(lang::f("log.analysis_error", {engine_text(line)}));
				if (req.kind == Request::Book) {
					info.book_done = ok;
					info.values_done = info.values_done || ok;
					info.book_failed = info.book_failed || error;
					if (book_id_ == id) book_id_ = 0;
					if (ok && req.pos == here) ask_missing = true;  // the best book move is known now
				} else if (req.kind == Request::Values) {
					info.values_done = ok;
					info.book_failed = info.book_failed || error;
					changed = true;  // the position shown, or a point of the graph
					if (values_id_ == id) values_id_ = 0;
				} else if (req.kind == Request::Graph) {
					info.book_done = ok;
					info.values_done = info.values_done || ok;
					info.book_failed = info.book_failed || error;
					changed = true;  // a point of the graph
					if (graph_id_ == id) graph_id_ = 0;
				} else if (req.kind == Request::Count) {
					info.count_done = ok;
					if (count_id_ == id) count_id_ = 0;
				} else if (req.kind == Request::Levels) {
					info.levels_done = ok;
					if (ok) info.levels_positions = f.num("positions").value_or(-1);
					else info.levels.clear();
					if (levels_id_ == id) levels_id_ = 0;
				} else if (req.kind == Request::Best) {
					info.best_done = done;
					info.best_error = done && f.num("error").value_or(0);
					info.best_lines = f.num("lines").value_or(-1);
					info.best_ends = f.num("ends").value_or(-1);
					info.best_incomplete = f.num("incomplete").value_or(-1);
					info.best_incomplete_ends = f.num("incomplete_ends").value_or(-1);
					if (best_id_ == id) best_id_ = 0;
				}
				requests_.erase(it);
			}
			if (req.pos == here) changed = true;
			continue;
		}
		if (const int mark = echo_marker(line); mark >= 0 && mark == s.ping_id) {
			s.ping_id = 0;  // the engine answers (watch)
			continue;
		}
		if (line.starts_with("Edax version")) {
			// "Edax version 4.5.5 Oct 19 2026 20:05:32 for Windows": the version and the day it was built
			std::string v = line.substr(13);
			if (const size_t f = v.find(" for "); f != std::string::npos) v.resize(f);
			s.version = widen(v);
			if (role == 0 && s.probe_id) {
				s.probe_id = 0;
				s.old = true;
				log(lang::f("log.old_engine", {engine_exe()}));
				loaded_now();
			}
			changed = true;
			continue;
		}
		if (line.starts_with("copyright")) continue;
		if (role == 1) {
			if (const int mark = echo_marker(line); mark >= 0) {
				if constexpr (measure::kOn) measure::trace("MARK M" + std::to_string(mark) + " start=M" + std::to_string(marker_id_) + " end=M" + std::to_string(hint_end_id_) + " busy=" + std::to_string(hint_busy_));
				if (mark == marker_id_) {
					hint_accept_ = true;
					s.loaded = true;
					measure::engine_answer(1);
				} else if (mark == hint_end_id_ && hint_busy_) {
					// the hint has ended: a move without a line (an engine that gave fewer) is not asked again
					PosInfo &info = cache_.get(position_of(hint_pos_));
					info.search_done = true;
					info.search_level = hint_level_;
					hint_busy_ = hint_accept_ = false;
					changed = true;
				}
				continue;
			}
			if (!hint_accept_) {
				if constexpr (measure::kOn) measure::trace("SKIP " + line);
				continue;  // lines of a search stopped before
			}
			if (auto h = parse_hint_line(line); h && !h->book) {
				if constexpr (measure::kOn)
					measure::trace("HINT " + position_of(hint_pos_).to_board_string() + " | " + line);
				PosInfo &info = cache_.get(position_of(hint_pos_));
				if (MoveEval *m = info.find(h->pv[0])) {
					m->searched = true;
					m->score = h->score;
					m->score_100 = h->score_100;
					m->depth = h->depth;
					m->selectivity = h->selectivity;
					m->bound = h->bound;
					m->pv = std::move(h->pv);
				}
				int done = 0;
				for (const auto &m : info.moves) done += m.searched;
				if (done == static_cast<int>(info.moves.size())) {
					info.search_done = true;
					info.search_level = hint_level_;
					hint_busy_ = hint_accept_ = false;
				}
				changed = true;  // the position shown, or a point of the graph
				continue;
			}
		}
		if (role == 0) {
			// the end of a learning command ("echo M<n>" after it), and its progress
			if (const int mark = echo_marker(line); mark >= 0) {
				if (learning_ && mark == learn_end_id_) learning_ended();
				else if (load_wait_.end_id && mark == load_wait_.end_id) load_answered(false);
				continue;
			}
			if (learning_) {
				learning_line(line);
				continue;
			}
		}
		// an engine without "book findline": the line is looked for without the book
		if (role == 0 && findline_id_ && line.starts_with("WARNING") && line.find("findline") != std::string::npos) {
			const std::string end = "@end id=" + std::to_string(findline_id_) + " count=0 unknown=1";
			requests_.erase(findline_id_);
			findline_answer(Fields(end), true);
			continue;
		}
		// an engine without "book reducecount" (and without book reduce): nothing is done
		if (role == 0 && reduce_.id && line.starts_with("WARNING") && line.find("reducecount") != std::string::npos) {
			requests_.erase(reduce_.id);
			reduce_.id = 0;
			reduce_.state = ReduceJob::Unknown;
			post(WM_REDUCE);
			continue;
		}
		// other lines of the engines go to the log (not the prompts and the search lines)
		if (line[0] == '<' || parse_hint_line(line)) continue;
		log(lang::t(role ? "engine.search" : "engine.main") + L": " + engine_text(line));
	}
	if (ended && (s.alive || s.lost)) {  // (lost: a command to it failed before its end came)
		s.alive = s.lost = false;
		log(lang::f("log.engine_ended", {lang::t(role ? "engine.search" : "engine.main")}));
		if (role == 0) {
			if (load_wait_.end_id) load_answered(true);  // (first: forget_main_requests forgets it)
			forget_main_requests();
			const int job = std::exchange(learn_end_id_, 0);
			if (learning_) {
				finish_moves(0, false, job);
				stop_waiting_script(ScriptWait::Learn);
			}
			cleanup_read_temps(0);
			learning_ = false;
			queue_running_ = false;
		} else {
			hint_busy_ = hint_accept_ = false;
		}
		changed = true;
	}
	if (book_read) {  // the position shown is asked now
		book_peek_.stop();
		if (book_bytes_) log(lang::f("log.book_loaded", {book_file(), size_text(*book_bytes_)}));
		else log(lang::f("log.book_missing", {book_file()}));
		if (s.alive) request_analysis();
	}
	if (held && !book_read && s.alive && !book_held()) request_analysis();  // the long job has ended
	if (ask_missing && s.alive && !learning_) {
		std::string out;
		request_missing(out, game_.now());
		send(0, out);
	}
	if (role == 0) pump_graph();
	else if (!hint_busy_) pump_search();
	// the computer waits for the book analysis of the position (its opening moves)
	if (role == 0 && com_waiting_book_) {
		const PosInfo *info = cache_.peek(game_.now());
		if (info && (info->values_done || info->book_failed)) {  // (failed: the move is searched)
			com_waiting_book_ = false;
			kill_timer(kTimerCom);
			com_think();
		}
	}
	if (std::exchange(progress_changed_, false) && !changed) paint_log();
	if (changed) {
		update_animation_timer();
		invalidate();
	}
	script_look();
}

std::string App::recent_book(int i) const
{
	const auto key = "recent" + std::to_string(i);
	return ini_.get(engine_section(kind_), key, ini_.get("books", key));
}

// Another book for the main engine (the menu, the recent books, a file dropped on the window).
void App::switch_book(std::wstring path)
{
	if (refuse_while_book_busy()) return;
	for (;;) {
		if (!is_full_path(path)) path = path_join(engine_dir(), path);
		const auto why = book_conflict(path);
		if (why.empty()) break;
		if (message(why + L"\n" + lang::t("ask.other_book"), MB_OKCANCEL | MB_ICONWARNING) != IDOK) return;
		path = pick_open(file_filter("filter.books", L"*.dat;*.dev*;*.store").c_str());
		if (path.empty() || refuse_while_book_busy()) return;
	}
	if (message(lang::f("ask.open_book", {path}), MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
		return;
	const char *sec = engine_section(kind_);
	const std::string p = narrow(path);
	ini_.set(sec, "book", p);
	// the recent books, newest first, up to 8
	std::vector<std::string> recent{p};
	for (int i = 1; i <= 8; ++i) {
		const std::string r = recent_book(i);
		if (!r.empty() && !iequals(r, p)) recent.push_back(r);
	}
	for (int i = 1; i <= 8; ++i)
		ini_.set(sec, "recent" + std::to_string(i), i <= static_cast<int>(recent.size()) ? recent[i - 1] : "");
	save_config();
	build_menu();

	restart_main_engine();
}

// The main engine closed and started again (another book, the book read again): its requests go with it, and it starts
// again when it has ended (after the save of its book: close_main_engine).
void App::restart_main_engine()
{
	if (refuse_while_saving()) return;
	book_peek_.stop();  // (the engine saves its book as it ends: the file is not open then)
	close_main_engine([this] {
		cache_.clear_book();
		start_engines();
		position_changed();
	});
}

// The missing lines as games (the moves from the start), one a line, for a file.
// the list of missing lines is of the position shown (it stays when moves are played in another tab, where it is not
// asked again)
bool App::missing_here() const
{
	return !missing_.lines.empty() && missing_.pos == key_of(game_.now());
}

void App::export_missing()
{
	if (!missing_here()) {
		set_status(lang::t("status.missing_none"));
		return;
	}
	const std::wstring file = pick_save(file_filter("filter.text", L"*.txt").c_str(), L"txt", L"missing.txt");
	if (!file.empty()) write_missing(file);
}

bool App::write_missing(const std::wstring &file)
{
	// a line a game from the start of the game: its board and side to move first when it is not the usual start (as the
	// list writes it), so that the list reads the moves from there
	std::vector<std::uint8_t> head;
	for (int i = 0; i < game_.cursor(); ++i)
		if (game_.moves()[i] != kPass) head.push_back(static_cast<std::uint8_t>(game_.moves()[i]));
	std::string out;
	for (const auto &ml : missing_.lines) {
		std::vector<std::uint8_t> moves = head;
		for (int mv : ml.moves)
			if (mv != kPass) moves.push_back(static_cast<std::uint8_t>(mv));
		if (ml.leaf != kNoMove && ml.leaf != kPass) moves.push_back(static_cast<std::uint8_t>(ml.leaf));
		out += list_line(game_.start(), moves);
		out += "\r\n";
	}
	// (as the other exports: the log says it with the file, written or not, also when the file cannot be opened)
	FILE *f = open_file(file, L"wb");
	bool ok = f != nullptr;
	if (ok) {
		const bool written = fwrite(out.data(), 1, out.size(), f) == out.size();
		ok = fclose(f) == 0 && written;  // (the last part is written as the file closes: a full drive fails there)
	}
	log(ok ? lang::f("status.missing_written", {std::to_wstring(missing_.lines.size()), file}) : lang::f("status.missing_failed", {file}));
	return ok;
}

// the move whose missing leaves are listed: the move chosen, else the best move of the book (only book moves
// have missing leaves; the search values would change the move again and again while they come)
int App::missing_target() const
{
	const Position &p = game_.now();
	if (selected_sq_ != kNoMove && p.can_play(selected_sq_)) return selected_sq_;
	const PosInfo *info = cache_.peek(p);
	if (!info) return kNoMove;
	int best = -999, sq = kNoMove;
	for (const auto &m : info->moves) {
		if (m.sq != kPass && m.in_book && m.book_value > best) {
			best = m.book_value;
			sq = m.sq;
		}
	}
	return sq;
}

void App::request_missing(std::string &out, const Position &p)
{
	if (tab_ != Tab::Book) return;
	const int sq = missing_target();
	if (sq == kNoMove) {
		// no book move here (yet): the list of another position goes
		stop_request(out, missing_id_);
		missing_ = MissingList{};
		return;
	}
	const PosKey key = key_of(p);
	const std::string params = "base=" + base_ + " stages=" + stages_ + " x=" + std::to_string(loss_x_) +
	                           " y=" + std::to_string(loss_y_);
	if (missing_.asked && missing_.pos == key && missing_.sq == sq && missing_.params == params) return;
	stop_request(out, missing_id_);
	missing_ = MissingList{};
	missing_.pos = key;
	missing_.sq = sq;
	missing_.params = params;
	missing_.asked = true;
	missing_scroll_ = 0;
	missing_id_ = ask_main(out, p, Request::Missing, "book missing", "sq=" + square_name(sq) + " " + params + " n=500");
}

// Every few seconds: an engine with nothing to do is asked an echo marker; one that has not answered it after
// 20 seconds does not answer and is closed and started again. (Busy engines are not asked: a learning command
// or a hint keeps the engine's main loop, and the answer would only come after it.)
void App::watch_engines()
{
	// If a WM_FRAME notification was lost while waiting for the screen (e.g., PostMessageW failed while learning
	// progress lines were held), drain them here once the next frame is ready so learning completion is never missed.
	if ((lines_wait_ || frame_waits_ || anim_frame_waits_ || log_frame_waits_) && gfx_.frame_ready(WM_FRAME))
		frame_came();
	const auto now = std::chrono::steady_clock::now();
	for (int role = 0; role < 2; ++role) {
		EngineSlot &s = eng_[role];
		if (!s.alive || !s.loaded) continue;
		const bool busy = role == 0 ? learning_ || load_wait_.end_id : hint_busy_;  // (a book loads: minutes for a large one)
		if (s.ping_id) {
			if (busy) {
				s.ping_id = 0;  // busy since: the answer comes later
				continue;
			}
			if (now - s.ping_sent < std::chrono::seconds(20)) continue;
			log(lang::f("log.engine_hung", {lang::t(role ? "engine.search" : "engine.main")}));
			s.ping_id = 0;
			s.proc.close(0);
			s.alive = false;
			s.board.reset();
			if (role == 0) {
				forget_main_requests();
				cleanup_read_temps(0);
			} else {
				hint_busy_ = hint_accept_ = hint_background_ = false;
			}
			start_engines();  // starts the one that is not running
			position_changed();
			continue;
		}
		if (busy || now - s.ping_sent < std::chrono::seconds(15)) continue;
		s.ping_id = new_id();
		s.ping_sent = now;
		send(role, "echo M" + std::to_string(s.ping_id) + "\n");
	}
}

}  // namespace ng
