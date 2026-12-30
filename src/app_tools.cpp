// The tool engine (solve, bench, count, perft, estimate and the base commands: a third engine started for one
// job and closed after it, reading no book), the book commands of the menus that run on the main engine like
// book learning, and the file dialogs.
#include "platform.h"

#include <atomic>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <utility>
#if defined(_WIN32)
#include <aclapi.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "app.h"
#include "form.h"
#include "lang.h"
#include "paths.h"

namespace ng {

std::wstring file_name(const std::wstring &p)
{
	const size_t s = p.find_last_of(L"\\/");
	return s == std::wstring::npos ? p : p.substr(s + 1);
}

std::wstring absolute(const std::wstring &base, const std::string &name)
{
	const std::wstring w = widen(name);
	if (is_full_path(w)) return w;
	return path_join(base, w);
}

std::wstring file_filter(const char *key, const wchar_t *patterns)
{
	std::wstring f = lang::t(key) + L" (" + patterns + L")";
	f += L'\0';
	f += patterns;
	f += L'\0';
	f += lang::t("filter.all");
	f += L'\0';
	f += L"*.*";
	f += L'\0';
	return f;
}

std::optional<int> ask_number(HWND owner, const std::wstring &title, const std::wstring &label, int value, int lo, int hi,
                              const std::wstring &note)
{
	std::vector<FormField> f(1);
	f[0] = number_field(label, value, lo, hi, note);
	if (!run_form(owner, title, f)) return std::nullopt;
	return std::stoi(f[0].text);
}

namespace {

constexpr const wchar_t *kGames = L"*.txt;*.ggf;*.sgf;*.pgn;*.wtb;*.edx";
constexpr const wchar_t *kBooks = L"*.dat;*.dev*;*.store;*.mrg;*.enh;*.fill*;*.lexp;*.leaf*;*.play;*.gam";

// whether any line of `commands` is a book command ("book" or "b", in any case)
bool has_book_command(std::string_view commands)
{
	for (size_t at = 0; at <= commands.size();) {
		const size_t end = std::min(commands.find('\n', at), commands.size());
		const std::string_view line = commands.substr(at, end - at);
		at = end + 1;
		const size_t b = line.find_first_not_of(" \t\r");
		if (b == std::string_view::npos) continue;
		const size_t e = std::min(line.find_first_of(" \t\r", b), line.size());
		const std::string w = lower(std::string(line.substr(b, e - b)));
		if (w == "book" || w == "b") return true;
	}
	return false;
}

void remove_empty_dir(const std::wstring &dir)
{
	if (dir.empty() || !WriteGuard::allows(dir)) return;
	std::error_code ec;
#if defined(_WIN32)
	std::filesystem::remove(dir, ec);
#else
	std::filesystem::remove(narrow(dir), ec);
#endif
}

bool is_wthor_ext(std::wstring_view ext)
{
	if (ext.size() != 4 || ext[0] != L'.') return false;
	return std::towlower(ext[1]) == L'w' && std::towlower(ext[2]) == L't' && std::towlower(ext[3]) == L'b';
}

std::wstring wthor_players_path(const std::wstring &path, size_t slash)
{
	return slash == std::wstring::npos ? std::wstring(L"WTHOR.JOU") : path_join(path.substr(0, slash), L"WTHOR.JOU");
}

bool same_target_path(const std::wstring &a, const std::wstring &b)
{
	if (a.empty() || b.empty()) return false;
	std::error_code eca, ecb;
#if defined(_WIN32)
	const auto ca = std::filesystem::weakly_canonical(std::filesystem::path(a), eca);
	const auto cb = std::filesystem::weakly_canonical(std::filesystem::path(b), ecb);
	if (!eca && !ecb) return same_file(ca.wstring(), cb.wstring());
#else
	const auto ca = std::filesystem::weakly_canonical(std::filesystem::path(narrow(a)), eca);
	const auto cb = std::filesystem::weakly_canonical(std::filesystem::path(narrow(b)), ecb);
	if (!eca && !ecb) return same_file(widen(ca.string()), widen(cb.string()));
#endif
	return same_file(a, b);
}

std::wstring make_unique_temp_dir(const std::wstring &temp_dir, int &counter, const wchar_t *prefix)
{
	for (int tries = 0; tries < 1000; ++tries) {
		const std::wstring dir = path_join(temp_dir, std::wstring(prefix) + std::to_wstring(++counter));
		if (make_dir(dir)) return dir;
	}
	return {};
}

// Copies the players file of `path`'s folder (WTHOR.JOU) into `dir` when it exists, and records the pair on `m`.
bool prepare_wthor_players(const std::wstring &path, size_t slash, const std::wstring &dir, App::PendingMove &m)
{
	const std::wstring players = wthor_players_path(path, slash);
	const std::wstring here = path_join(dir, L"WTHOR.JOU");
	if (file_exists(players) && !copy_file(players, here)) return false;
	m.also_from = here;
	m.also_to = players;
	return true;
}

std::mutex g_share_cache_mutex;
std::unordered_map<std::wstring, std::chrono::steady_clock::time_point> g_unreachable_shares;
std::function<std::chrono::steady_clock::time_point()> g_share_clock;
std::atomic<size_t> g_share_probes{0};

#ifdef _WIN32
constexpr auto kUnreachableShareTtl = std::chrono::seconds(60);

std::chrono::steady_clock::time_point share_now()
{
	std::function<std::chrono::steady_clock::time_point()> clock;
	{
		std::lock_guard<std::mutex> lock(g_share_cache_mutex);
		clock = g_share_clock;
	}
	return clock ? clock() : std::chrono::steady_clock::now();
}

// UNC 共有の根（\\host\share）を小文字で取り出す。共有でなければ空。
std::wstring unc_share_key(const std::wstring &name)
{
	auto is_sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
	size_t i = 0;
	if (name.size() >= 8 && is_sep(name[0]) && is_sep(name[1]) && name[2] == L'?' && is_sep(name[3]) &&
	    std::towlower(name[4]) == L'u' && std::towlower(name[5]) == L'n' && std::towlower(name[6]) == L'c' && is_sep(name[7])) {
		i = 8;
	} else if (name.size() >= 3 && is_sep(name[0]) && is_sep(name[1]) && name[2] != L'?' && name[2] != L'.' && !is_sep(name[2])) {
		i = 2;
	} else {
		return {};
	}
	const size_t host_start = i;
	while (i < name.size() && !is_sep(name[i])) ++i;
	if (i == host_start || i >= name.size()) return {};
	const size_t host_end = i;
	while (i < name.size() && is_sep(name[i])) ++i;
	const size_t share_start = i;
	while (i < name.size() && !is_sep(name[i])) ++i;
	if (i == share_start) return {};
	const size_t share_end = i;
	std::wstring key = L"\\\\";
	key.reserve(2 + (host_end - host_start) + 1 + (share_end - share_start));
	for (size_t k = host_start; k < host_end; ++k) key.push_back(static_cast<wchar_t>(std::towlower(name[k])));
	key.push_back(L'\\');
	for (size_t k = share_start; k < share_end; ++k) key.push_back(static_cast<wchar_t>(std::towlower(name[k])));
	return key;
}

bool is_unreachable_share_cached(const std::wstring &share_key)
{
	const auto now = share_now();
	std::lock_guard<std::mutex> lock(g_share_cache_mutex);
	const auto it = g_unreachable_shares.find(share_key);
	if (it == g_unreachable_shares.end()) return false;
	if (now - it->second < kUnreachableShareTtl) return true;
	g_unreachable_shares.erase(it);
	return false;
}

void remember_unreachable_share(const std::wstring &share_key)
{
	const auto now = share_now();
	std::lock_guard<std::mutex> lock(g_share_cache_mutex);
	for (auto it = g_unreachable_shares.begin(); it != g_unreachable_shares.end();) {
		if (now - it->second >= kUnreachableShareTtl) it = g_unreachable_shares.erase(it);
		else ++it;
	}
	g_unreachable_shares[share_key] = now;
}

void forget_unreachable_share(const std::wstring &share_key)
{
	std::lock_guard<std::mutex> lock(g_share_cache_mutex);
	g_unreachable_shares.erase(share_key);
}

// 共有に届くか確かめ、届かない結果を 60 秒だけ覚える。保存先の側など use_cache=false の時は覚えだけで断らない。
bool probe_unc_share(const std::wstring &share_key, bool use_cache = true)
{
	if (use_cache && is_unreachable_share_cached(share_key)) return false;
	g_share_probes.fetch_add(1, std::memory_order_relaxed);
	const std::wstring root = share_key + L'\\';
	if (GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES) {
		forget_unreachable_share(share_key);
		return true;
	}
	const DWORD err = GetLastError();
	if (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
		forget_unreachable_share(share_key);
		return true;
	}
	remember_unreachable_share(share_key);
	return false;
}
#endif

#ifdef _WIN32
// \\?\ 以外の Windows パスは作成時に各要素末尾の '.' と半角空白が削られる。
std::optional<std::filesystem::path> normalize_win_components(const std::wstring &name)
{
	namespace fs = std::filesystem;
	if (name.starts_with(L"\\\\?\\")) return fs::path(name);
	fs::path in(name), out;
	const auto root_name = in.root_name();
	const auto root_dir = in.root_directory();
	if (!root_name.empty()) out /= root_name;
	if (!root_dir.empty()) out /= root_dir;
	for (const auto &part : in.relative_path()) {
		std::wstring s = part.wstring();
		if (s != L"." && s != L"..") {
			while (!s.empty() && (s.back() == L'.' || s.back() == L' ')) s.pop_back();
			if (s.empty()) {
				if (!part.empty()) return std::nullopt;
				continue;
			}
		}
		out /= s;
	}
	return out;
}
#endif

}  // namespace

void reset_unreachable_share_cache()
{
	std::lock_guard<std::mutex> lock(g_share_cache_mutex);
	g_unreachable_shares.clear();
	g_share_probes.store(0, std::memory_order_relaxed);
}

void set_unreachable_share_clock(std::function<std::chrono::steady_clock::time_point()> clock)
{
	std::lock_guard<std::mutex> lock(g_share_cache_mutex);
	g_share_clock = std::move(clock);
}

size_t unreachable_share_probe_count()
{
	return g_share_probes.load(std::memory_order_relaxed);
}

#ifdef _WIN32
namespace {
std::mutex g_acl_probe_mutex;
std::function<std::optional<bool>(const std::wstring &)> g_acl_probe;
}  // namespace

void set_volume_acl_probe(std::function<std::optional<bool>(const std::wstring &)> probe)
{
	std::lock_guard<std::mutex> lock(g_acl_probe_mutex);
	g_acl_probe = std::move(probe);
}

bool volume_supports_acls(const std::wstring &path)
{
	std::function<std::optional<bool>(const std::wstring &)> probe;
	{
		std::lock_guard<std::mutex> lock(g_acl_probe_mutex);
		probe = g_acl_probe;
	}
	if (probe) {
		if (const auto forced = probe(path)) return *forced;
	}
	if (path.empty()) return true;
	std::wstring volume(std::max<size_t>(MAX_PATH, path.size() + 2), L'\0');
	if (!GetVolumePathNameW(path.c_str(), volume.data(), static_cast<DWORD>(volume.size()))) return true;
	DWORD fs_flags = 0;
	if (!GetVolumeInformationW(volume.c_str(), nullptr, 0, nullptr, nullptr, &fs_flags, nullptr, 0)) return true;
	return (fs_flags & FILE_PERSISTENT_ACLS) != 0;
}
#endif

std::wstring App::book_conflict(const std::wstring &path, bool include_own,
                                const std::vector<std::wstring> &inputs) const
{
	namespace fs = std::filesystem;
	enum class ResolveKind { Ok, DetachedDrive, UnreachableShare, Failed };
	// 存在しない名前だけは親を解決して比較する。権限不足や壊れたリンクを新規扱いにしない。
	auto resolve = [](const std::wstring &name, fs::path &real, bool &exists, bool use_share_cache) -> ResolveKind {
		if (name.empty() || name.find(L'\0') != name.npos) return ResolveKind::Failed;
#ifdef _WIN32
		const size_t drive = name.starts_with(L"\\\\?\\") ? 4 : 0;
		if (name.starts_with(L"\\\\.\\") || name.find(L':', drive + 2) != name.npos ||
		    (name.size() > drive + 1 && name[drive + 1] == L':' &&
		     (name.size() == drive + 2 || (name[drive + 2] != L'\\' && name[drive + 2] != L'/'))))
			return ResolveKind::Failed;
		const auto share = unc_share_key(name);
		const auto norm = normalize_win_components(name);
		if (!norm) return ResolveKind::Failed;
		const fs::path &p = *norm;
		if (!share.empty() && !probe_unc_share(share, use_share_cache)) {
			exists = false;
			real = p.lexically_normal();
			return ResolveKind::UnreachableShare;
		}
#else
		const fs::path p(narrow(name));
		if (widen(p.string()) != name) return ResolveKind::Failed;
#endif
		std::error_code ec;
#ifdef _WIN32
		// 外れているドライブにはファイルが無いので、名前だけを比べる。ec が非ゼロ（在るか不明）なら断る。
		if (name.size() > drive + 2 && name[drive + 1] == L':') {
			const bool drive_there = fs::exists(name.substr(0, drive + 2) + L'\\', ec);
			if (ec) return ResolveKind::Failed;
			if (!drive_there) {
				exists = false;
				real = p.lexically_normal();
				return ResolveKind::DetachedDrive;
			}
		}
		ec.clear();
#endif
		exists = fs::exists(p, ec);
		if (ec) return ResolveKind::Failed;
		if (!exists) {
			for (auto parent = p; !parent.empty(); parent = parent.parent_path()) {
				const auto st = fs::symlink_status(parent, ec);
				if (fs::exists(st)) {
					if (!fs::exists(parent, ec) || ec) return ResolveKind::Failed;
					break;
				}
				if (parent == parent.parent_path()) {
#ifdef _WIN32
					if (!share.empty()) {
						real = p.lexically_normal();
						return ResolveKind::UnreachableShare;
					}
#endif
					return ResolveKind::Failed;
				}
				if (st.type() != fs::file_type::not_found) return ResolveKind::Failed;
			}
		}
		real = fs::weakly_canonical(p, ec);
		if (ec || real.empty()) return ResolveKind::Failed;
#ifdef _WIN32
		if (const auto real_share = unc_share_key(real.native()); !real_share.empty())
			forget_unreachable_share(real_share);
#endif
		return ResolveKind::Ok;
	};
	const auto other = other_kind();
	fs::path target;
	bool present = false;
	// 翻訳が空でも拒否を表す文字列を空にしない。
	auto error = [&](const std::wstring &name) {
		auto reason = lang::f("err.other_book", {name, path});
		return reason.empty() ? std::wstring(L"err.other_book") : reason;
	};
	auto unknown = [&] {
		auto reason = lang::f("err.book_path_unknown", {path});
		return reason.empty() ? std::wstring(L"err.book_path_unknown") : reason;
	};
	const auto target_res = resolve(path, target, present, false);
	if (target_res == ResolveKind::Failed || target_res == ResolveKind::UnreachableShare) return unknown();
	bool failed = false;
	auto matches = [&](const std::wstring &file) {
		fs::path real;
		bool exists = false;
		const auto res = resolve(file, real, exists, true);
		if (res != ResolveKind::Ok) {
			// 外れたドライブ・届かない共有・先の無いリンク・見られないフォルダーにある book は、名前だけを比べる。
			// 使っていないエンジンの設定のために、設定の保存や一時フォルダーなど、ほかの場所への書き込みまで断らない（断ると GUI が起動しない）。
#ifdef _WIN32
			if (real.empty()) {
				const auto norm = normalize_win_components(file);
				real = (norm ? *norm : fs::path(file)).lexically_normal();
			}
			return same_file(path, file) || same_file(target.native(), real.native());
#else
			if (real.empty()) real = fs::path(narrow(file)).lexically_normal();
			return same_file(path, file) || same_file(widen(target.native()), widen(real.native()));
#endif
		}
		if (present && exists) {
			std::error_code ec;
			if (fs::equivalent(target, real, ec)) return true;
			if (ec) failed = true;
		}
#ifdef _WIN32
		return same_file(target.native(), real.native());
#else
		return same_file(widen(target.native()), widen(real.native()));
#endif
	};
	if (include_own && matches(book_file())) return error(engine_name());
	// book_file は未指定のときだけ、旧版を含む実際のエンジンの既定名を返す。
	if (matches(book_file(other)))
		return error(lang::t(other == EngineKind::Newedax ? "engine.newedax" : "engine.nikque"));
	if (!inputs.empty()) {
		auto overwrite = [&](const std::wstring &input) {
			auto reason = lang::f("err.settings_overwrite", {path, input});
			return reason.empty() ? unknown() : reason;
		};
		for (const auto &input : inputs)
			if (!input.empty() && matches(input)) return overwrite(input);
		// 開いていない棋譜でも、専用の拡張子がある既存ファイルはログで消さない。
		// .txt は通常のログにも使うため、上で入力として判明したものだけを守る。
		if (present) {
#ifdef _WIN32
			const auto ext = lower(narrow(target.extension().wstring()));
#else
			const auto ext = lower(target.extension().string());
#endif
			if (ext == ".ggf" || ext == ".sgf" || ext == ".pgn" || ext == ".wtb" || ext == ".edx")
				return overwrite(path);
		}
	}
	return failed ? unknown() : std::wstring();
}

// エンジンが出力名に付け足す名前。起動前には子の番号が決まらないので、
// 既存の途中保存と掃除の候補を同じフォルダーで調べる。中身は開かない。
bool App::engine_aux_conflict(const std::wstring &file, bool book) const
{
	namespace fs = std::filesystem;
#ifdef _WIN32
	if (const auto share = unc_share_key(file); !share.empty() && !probe_unc_share(share, false)) return true;
	const fs::path path(file);
#else
	const fs::path path(narrow(file));
#endif
	std::error_code ec;
	const auto dir = path.parent_path();
	const auto name = file_name(file);
	if (book) {
		// file_add_ext は FILENAME_MAX - 1 バイトに収めるため末尾を切り詰める。
		// 切り詰めが起きる長さの book は、切り詰め後の補助ファイル名（およびその .tmp.*）も照らす。
		const auto encoded = acp(file);
		if (!encoded) {
			if (file.size() + 12 >= FILENAME_MAX) return true;
		} else if (encoded->size() + 12 >= FILENAME_MAX) {
			auto add_ext = [](const std::string &b, std::string_view ext) {
				const size_t n_ext = std::min(ext.size(), static_cast<size_t>(FILENAME_MAX - 1));
				const size_t n_base = std::min(b.size(), static_cast<size_t>(FILENAME_MAX - 1) - n_ext);
				return b.substr(0, n_base) + std::string(ext.substr(0, n_ext));
			};
			auto check_derived = [&](const std::string &bytes) -> bool {
				const auto decoded = decode_text(bytes, engine_code_page());
				if (!decoded) return true;
				std::wstring cand = *decoded;
#ifdef _WIN32
				if (cand.size() >= MAX_PATH && !cand.starts_with(L"\\\\?\\") && is_full_path(cand)) {
					const auto norm = fs::path(cand).lexically_normal().wstring();
					if (norm.starts_with(L"\\\\")) cand = L"\\\\?\\UNC\\" + norm.substr(2);
					else cand = L"\\\\?\\" + norm;
				}
#endif
				return !book_conflict(cand, true).empty();
			};
			std::vector<std::wstring> trunc_leaves;
			static constexpr const char *kBookExts[] = {
			    ".dep", ".err", ".fill", ".fill2", ".dev", ".dev2", ".dev3",
			    ".leaf", ".leaf2", ".leaf3", ".leaf4", ".enh", ".gam", ".ext",
			    ".play", ".play-to", ".exh", ".lexp", ".mrg", ".store", ".learn",
			};
			for (const char *ext : kBookExts) {
				const std::string out = add_ext(*encoded, ext);
				if (check_derived(out)) return true;
				if (std::string_view(ext) == ".store") {
					if (check_derived(out + ".recovery")) return true;
				} else if (std::string_view(ext) == ".learn") {
					if (check_derived(add_ext(out, ".tmp")) || check_derived(out + ".invalid")) return true;
				} else if (std::string_view(ext) == ".play-to") {
					if (check_derived(add_ext(out, ".tmp"))) return true;
				}
				if (const auto dec = decode_text(out, engine_code_page())) trunc_leaves.push_back(file_name(*dec));
			}
			if (!trunc_leaves.empty() && fs::exists(dir, ec) && !ec) {
				for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
#ifdef _WIN32
					const auto leaf = it->path().filename().wstring();
#else
					const auto leaf = widen(it->path().filename().string());
#endif
					for (const auto &tl : trunc_leaves) {
						if (leaf.size() <= tl.size() || leaf[tl.size()] != L'.' || !same_file(tl, leaf.substr(0, tl.size()))) continue;
						const auto sfx = lower(narrow(leaf.substr(tl.size())));
						if (sfx.starts_with(".tmp.") &&
						    !book_conflict(file.substr(0, file.size() - name.size()) + leaf, true).empty())
							return true;
					}
				}
				if (ec) return true;
			}
		}
	}
	ec.clear();
	if (!fs::exists(dir, ec)) return !!ec;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
#ifdef _WIN32
		const auto leaf = it->path().filename().wstring();
#else
		const auto leaf = widen(it->path().filename().string());
#endif
		if (leaf.size() <= name.size() || leaf[name.size()] != L'.' || !same_file(name, leaf.substr(0, name.size()))) continue;
		const auto suffix = lower(narrow(leaf.substr(name.size())));
		if (suffix.starts_with(".tmp.") || suffix.starts_with(".saving.") || suffix.starts_with(".writing") ||
		    (book && (suffix.find(".tmp.") != suffix.npos || suffix.starts_with(".store") || suffix == ".mrg" ||
		              suffix.starts_with(".learn") || suffix.starts_with(".play") || suffix.starts_with(".dev") ||
		              suffix.starts_with(".leaf") || suffix.starts_with(".fill") || suffix == ".gam" || suffix == ".dep" ||
		              suffix == ".lexp" || suffix == ".err" || suffix == ".enh" || suffix == ".ext" || suffix == ".exh"))) {
			if (!book_conflict(file.substr(0, file.size() - name.size()) + leaf, true).empty()) return true;
		}
	}
	return !!ec;
}

void App::JobFiles::cancel()
{
	for (const PendingMove &m : moves) {
		delete_file(m.from);
		if (!m.also_from.empty()) delete_file(m.also_from);
		remove_empty_dir(m.temp_dir);
	}
	for (const TempRead &r : reads) {
		for (const std::wstring &f : r.files) delete_file(f);
		remove_empty_dir(r.temp_dir);
	}
	release();
}

void App::commit_job_files(int role, int job, JobFiles &files)
{
	for (PendingMove &m : files.moves) {
		m.role = role;
		m.job = job;
		moves_after_job_.push_back(std::move(m));
	}
	for (TempRead &r : files.reads) {
		r.role = role;
		r.job = job;
		reads_after_job_.push_back(std::move(r));
	}
	for (std::wstring &w : files.writes) active_writes_.push_back({std::move(w), role, job});
	files.release();
}

int App::write_conflict_role(const std::vector<std::wstring> &targets) const
{
	for (const std::wstring &t : targets) {
		for (const ActiveWrite &w : active_writes_)
			if (same_target_path(w.path, t)) return w.role;
		for (const PendingMove &m : moves_after_job_)
			if (same_target_path(m.to, t) || (!m.also_to.empty() && same_target_path(m.also_to, t))) return m.role;
	}
	return -1;
}

std::optional<std::string> App::engine_path_or_say(const std::wstring &path, FileUse use, int role, JobFiles *staged)
{
	if (path.find_first_of(L"\r\n\t") != path.npos) {
		message(lang::f("err.engine_path", {path}), MB_ICONWARNING);
		return std::nullopt;
	}
	const size_t slash = path.find_last_of(L"\\/"), dot = path.find_last_of(L'.');
	const std::wstring ext = dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) ? path.substr(dot) : L"";
	const bool wthor = is_wthor_ext(ext);
	std::vector<std::wstring> write_targets;
	if (use != FileUse::Read) {
		write_targets.push_back(path);
		if (wthor) write_targets.push_back(wthor_players_path(path, slash));
		for (const auto &target : write_targets) {
			// Direct の出力は、道具以外なら今の book への book save を許す。
			if (const auto why = book_conflict(target, role != 0 || use != FileUse::Direct || target != path); !why.empty()) {
				message(why, MB_ICONWARNING);
				return std::nullopt;
			}
		}
		if (const int conflict = write_conflict_role(write_targets); conflict >= 0) {
			message(lang::t(conflict == 0 ? "learn.busy" : "tool.busy"), MB_ICONINFORMATION);
			return std::nullopt;
		}
	}
	auto record_writes = [&] {
		for (const std::wstring &t : write_targets) {
			if (staged) staged->writes.push_back(t);
			else active_writes_.push_back({t, role, 0});
		}
	};
	if (use == FileUse::Read) {
		if (auto p = engine_path(path, true)) {
			if (staged && role == 2) staged->direct_reads.push_back(path);
			return p;
		}
	}
	if (use == FileUse::Direct) {
		// (the file keeps its own name there: the engine writes another file and renames it to the name it was given, so
		// a file given whole in its short form would stay under its short name)
		if (auto p = engine_path(path, false)) {
			record_writes();
			return p;
		}
	}
	// a file read on a drive without short names, and every file written (stopped or failed, the job leaves the file
	// there as it was): through the temporary folder (the extension is kept: it tells the engine the form of the file).
	// A WThor file goes in a folder of its own with its companion files (WTHOR.JOU, and WTHOR.TRN when reading).
	std::wstring dir, tmp;
	bool made_dir = false;
	std::optional<std::string> tp;
	if (wthor || use == FileUse::Replace) {
		dir = make_unique_temp_dir(temp_dir_, temp_files_, use == FileUse::Replace ? L"r" : L"f");
		made_dir = !dir.empty();
		if (made_dir) {
			tmp = path_join(dir, (use == FileUse::Read ? L"in" : L"out") + ext);
			tp = engine_path(tmp, false);
		}
	} else {
		for (int tries = 0; tries < 1000; ++tries) {
			const std::wstring cand = path_join(temp_dir_, L"f" + std::to_wstring(++temp_files_) + ext);
			if (!path_exists(cand)) {
				tmp = cand;
				tp = engine_path(tmp, false);
				break;
			}
		}
	}
	if (!tp || (use != FileUse::Read && !book_conflict(tmp, true).empty())) {
		if (made_dir) remove_empty_dir(dir);
		message(lang::f("err.engine_path", {path}), MB_ICONWARNING);
		return std::nullopt;
	}
	if (use == FileUse::Read) {
		TempRead tr;
		tr.temp_dir = dir;
		tr.source = path;
		tr.engine_name = *tp;
		tr.role = role;
		auto fail_read = [&] {
			for (const std::wstring &f : tr.files) delete_file(f);
			if (made_dir) remove_empty_dir(dir);
			message(lang::f("err.engine_path", {path}), MB_ICONWARNING);
			return std::nullopt;
		};
		if (wthor) {
			const std::wstring src_dir = slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
			for (const wchar_t *name : {L"WTHOR.JOU", L"WTHOR.TRN"}) {
				const std::wstring src = path_join(src_dir, name);
				if (!file_exists(src)) continue;
				const std::wstring dst = path_join(dir, name);
				if (!copy_file(src, dst)) return fail_read();
				tr.files.push_back(dst);
			}
		}
		if (!copy_file(path, tmp)) return fail_read();
		tr.files.push_back(tmp);
		log(lang::f("log.file_via_temp", {path}));
		(staged ? staged->reads : reads_after_job_).push_back(std::move(tr));
		return tp;
	}
	PendingMove m{tmp, path, role, use == FileUse::Replace};
	m.temp_dir = dir;
	m.direct = use == FileUse::Direct;
	if (wthor) {
		// from before the players are read until they are back in their place, for all the windows: the names another
		// window adds to WTHOR.JOU meanwhile would be lost (the file of the lock goes with it)
		const std::wstring lock_file = write_targets.back() + L".lock";
		m.players_lock = std::make_unique<FileLock>();
		if (!m.players_lock->lock(lock_file, true, true)) {
			remove_empty_dir(dir);
			if (path_exists(lock_file)) message(lang::t("tool.busy"), MB_ICONINFORMATION);
			else message(lang::f("err.engine_path", {path}), MB_ICONWARNING);  // (no such folder, or not writable)
			return std::nullopt;
		}
	}
	if (wthor && !prepare_wthor_players(path, slash, dir, m)) {
		if (made_dir) remove_empty_dir(dir);
		message(lang::f("err.engine_path", {path}), MB_ICONWARNING);
		return std::nullopt;
	}
	if (use == FileUse::Rewrite) {
		if (!copy_file(path, tmp)) {
			if (!m.also_from.empty()) delete_file(m.also_from);
			if (made_dir) remove_empty_dir(dir);
			message(lang::f("err.engine_path", {path}), MB_ICONWARNING);
			return std::nullopt;
		}
		log(lang::f("log.file_via_temp", {path}));
	}
	record_writes();
	(staged ? staged->moves : moves_after_job_).push_back(std::move(m));  // written there, then moved
	return tp;
}

// A file the job writes whole: the engine writes it in a folder of its own in the temporary folder (a new file: the
// engine adds to a file already there), and it takes the place of the file only when the job has ended well
// (finish_moves); the file there stays as it was when the job is not started, is stopped or says an error. A WThor
// file goes with the players of its folder (WTHOR.JOU), which the engine reads and adds to.
std::optional<std::string> App::replace_path_or_say(const std::wstring &path, int role, JobFiles *staged)
{
	return engine_path_or_say(path, FileUse::Replace, role, staged);
}

void App::job_error(int role)
{
	const int job = role == 2 ? tool_end_id_ : role == 0 ? learn_end_id_ : 0;
	if (job) stop_waiting_script(role == 2 ? ScriptWait::Tool : ScriptWait::Learn);
	for (auto &m : moves_after_job_)
		if (m.role == role && m.job == job) m.failed = true;
}

namespace {

bool complete_book_text(const std::wstring &file)
{
	FILE *f = open_file(file, L"rb");
	if (!f) return false;
	char tail[128];
	size_t n = 0;
	if (seek64(f, 0, SEEK_END) == 0) {
		const auto end = tell64(f);
		if (end > 0 && seek64(f, std::max(0LL, end - 127), SEEK_SET) == 0)
			n = fread(tail, 1, sizeof tail - 1, f);
	}
	const bool read_ok = !ferror(f);
	fclose(f);
	if (!read_ok || n == 0 || tail[n - 1] != '\n') return false;
	std::string_view line(tail, n - 1);
	if (line.ends_with("\r")) line.remove_suffix(1);
	const size_t last = line.rfind('\n');
	if (last != std::string_view::npos) line.remove_prefix(last + 1);
	if (!line.starts_with("% depth ")) return false;
	line.remove_prefix(8);
	return !line.empty() && line.find_first_not_of("0123456789") == std::string_view::npos;
}

#if !defined(_WIN32)
bool sync_fd(int fd, bool readonly_ok)
{
	for (;;) {
		if (::fsync(fd) == 0) return true;
		if (errno == EINTR) continue;
		return errno == EINVAL || errno == EROFS || errno == EOPNOTSUPP || errno == ENOTSUP ||
		       (readonly_ok && errno == EBADF);
	}
}

bool sync_file(const std::string &path)
{
	int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	bool readonly = false;
	if (fd < 0) {
		fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		readonly = true;
	}
	if (fd < 0) return false;
	const bool ok = sync_fd(fd, readonly);
	::close(fd);
	return ok;
}

void sync_dir(const std::string &file_path)
{
	const size_t slash = file_path.find_last_of('/');
	const std::string dir =
	    slash == std::string::npos ? std::string(".") : (slash == 0 ? std::string("/") : file_path.substr(0, slash));
	const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) return;
	sync_fd(fd, true);
	::close(fd);
}
#endif

// `from` put in the place of `to`: renamed when both are on the same drive, else copied next to `to` and that copy
// renamed over it (`to` is never left half written). Taken away from its place when it could be.
bool put_in_place(App &app, const std::wstring &from, const std::wstring &to, bool allow_own_book = false)
{
	if (!WriteGuard::allows(from) || !WriteGuard::allows(to, allow_own_book)) return false;
	auto warn = [&] { app.log(lang::f("log.file_permissions", {to})); };
#if defined(_WIN32)
	// 置換先のアクセス許可と、親からの継承の有無を保つ。
	std::vector<BYTE> security;
	PACL acl = nullptr;
	BOOL present = FALSE, defaulted = FALSE;
	DWORD flags = DACL_SECURITY_INFORMATION;
	if (file_exists(to) && volume_supports_acls(to)) {
		DWORD size = 0;
		GetFileSecurityW(to.c_str(), flags, nullptr, 0, &size);
		security.resize(size);
		SECURITY_DESCRIPTOR_CONTROL control{};
		DWORD revision = 0;
		if (!size || !GetFileSecurityW(to.c_str(), flags, security.data(), size, &size) ||
		    !GetSecurityDescriptorControl(security.data(), &control, &revision) ||
		    !GetSecurityDescriptorDacl(security.data(), &present, &acl, &defaulted) || !present) {
			security.clear();
			warn();
		} else {
			flags |= (control & SE_DACL_PROTECTED) ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION;
		}
	}
	auto apply = [&](const std::wstring &file) {
		if (security.empty()) return;
		auto name = file;
		if (SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, flags, nullptr, nullptr, acl, nullptr) != ERROR_SUCCESS) warn();
	};
	apply(from);
#else
	const std::string from_u8 = narrow(from);
	const std::string to_u8 = narrow(to);
	if (widen(from_u8) != from || widen(to_u8) != to) return false;
	const size_t slash = to_u8.find_last_of('/');
	const std::string to_dir =
	    slash == std::string::npos ? std::string(".") : (slash == 0 ? std::string("/") : to_u8.substr(0, slash));
	struct stat st{};
	const bool existing = ::lstat(to_u8.c_str(), &st) == 0;
	const bool existing_reg = existing && S_ISREG(st.st_mode);
	const int to_err = existing ? 0 : errno;
	if (!sync_file(from_u8)) return false;
	if (existing_reg) {
		// 別のファイルシステムではコピーが済むまで読み取り権限を変えない。
		// 保存先がシンボリックリンクでも、置換が起きる親フォルダーと同じファイルシステムかで判定する。
		struct stat source{}, parent_st{};
		if (::lstat(from_u8.c_str(), &source) != 0 || ::stat(to_dir.c_str(), &parent_st) != 0) warn();
		else if (source.st_dev == parent_st.st_dev && ::chmod(from_u8.c_str(), st.st_mode & 0777) != 0) warn();
	} else if (!existing && to_err != ENOENT) warn();
#endif
	if (move_file(from, to, false, allow_own_book)) {
#if !defined(_WIN32)
		sync_dir(to_u8);
#endif
		return true;
	}
#if defined(_WIN32)
	std::wstring part;
	const auto prefix = to + L".part" + std::to_wstring(process_id());
	for (unsigned i = 0; ; ++i) {
		part = i ? prefix + L"-" + std::to_wstring(i) : prefix;
		if (!WriteGuard::allows(part)) return false;
		if (CopyFileW(from.c_str(), part.c_str(), TRUE)) break;
		const DWORD error = GetLastError();
		if (i == 99 || (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS &&
		                !(error == ERROR_ACCESS_DENIED && path_exists(part)))) return false;
	}
	apply(part);
	const bool copied = true;
#else
	std::wstring part;
	std::string part_u8;
	int fd = -1;
	const std::wstring prefix = to + L".part" + std::to_wstring(process_id());
	const mode_t create_mode = existing_reg ? static_cast<mode_t>(0600) : static_cast<mode_t>(0666);
	for (unsigned i = 0; ; ++i) {
		part = i ? prefix + L"-" + std::to_wstring(i) : prefix;
		if (!WriteGuard::allows(part)) return false;
		part_u8 = narrow(part);
		if (widen(part_u8) != part) return false;
		fd = ::open(part_u8.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, create_mode);
		if (fd >= 0) break;
		if (i == 99 || errno != EEXIST) return false;
	}
	FILE *out = ::fdopen(fd, "wb");
	if (!out) {
		::close(fd);
		delete_file(part);
		return false;
	}
	bool copied = false;
	if (FILE *in = open_file(from, L"rb")) {
		char buf[16384];
		while (const size_t n = fread(buf, 1, sizeof buf, in))
			if (fwrite(buf, 1, n, out) != n) break;
		copied = feof(in) && !ferror(in) && !ferror(out) && fflush(out) == 0 && sync_fd(fd, false);
		if (copied && existing_reg) {
			if (::fchmod(fd, st.st_mode & 0777) != 0) warn();
		}
		fclose(in);
	}
	if (fclose(out) != 0) copied = false;
#endif
	if (!copied || !move_file(part, to, false, allow_own_book)) {
		delete_file(part);
		return false;
	}
#if !defined(_WIN32)
	sync_dir(to_u8);
#endif
	delete_file(from);  // (one left in the temporary folder goes with it when the program ends)
	return true;
}

}  // namespace

// after a job of the engine: the files it wrote in the temporary folder go to their places only when the job has
// ended well and said no error (and for book export, ended with a complete depth line); returns false if any output
// file was discarded or failed to move into place.
bool App::finish_moves(int role, bool ended_well, int job)
{
	bool all_ok = true;
	for (auto it = moves_after_job_.begin(); it != moves_after_job_.end();) {
		if (it->role != role || it->job != job) {
			++it;
			continue;
		}
		const bool written = file_exists(it->from);
		if (!written && it->optional) {
			// (nothing to put in place)
		} else if (!ended_well || it->failed || !written ||
		           !book_conflict(it->to, role != 0 || !it->direct).empty() ||
		           (!it->also_to.empty() && !book_conflict(it->also_to, true).empty()) ||
		           (it->book_text && !complete_book_text(it->from))) {
			all_ok = false;
			log(lang::f("log.file_not_replaced", {it->to}));
			delete_file(it->from);
			if (!it->also_from.empty()) delete_file(it->also_from);
		} else {
			const bool players = !it->also_from.empty() && file_exists(it->also_from);
			const bool had_players = players && path_exists(it->also_to);
			const std::wstring backup = path_join(it->temp_dir, L"old.jou");
			bool ok = !players || ((!had_players || copy_file(it->also_to, backup)) &&
			                       put_in_place(*this, it->also_from, it->also_to));
			if (ok && !put_in_place(*this, it->from, it->to, role == 0 && it->direct)) {
				ok = false;
				if (players) {
					if (had_players) {
						if (!put_in_place(*this, backup, it->also_to))
							log(lang::f("log.file_not_moved", {it->also_to, backup}));
					} else {
						delete_file(it->also_to);
						if (path_exists(it->also_to)) log(lang::f("log.file_not_replaced", {it->also_to}));
					}
				}
			} else if (had_players) delete_file(backup);
			log(lang::f(ok ? "log.file_moved" : "log.file_not_moved", {it->to, it->from}));
			if (!ok) all_ok = false;
		}
		remove_empty_dir(it->temp_dir);
		it = moves_after_job_.erase(it);
	}
	for (auto it = reads_after_job_.begin(); it != reads_after_job_.end();) {
		if (it->role != role || it->job != job) {
			++it;
			continue;
		}
		for (const std::wstring &f : it->files) delete_file(f);
		remove_empty_dir(it->temp_dir);
		it = reads_after_job_.erase(it);
	}
	for (auto it = active_writes_.begin(); it != active_writes_.end();) {
		if (it->role == role && it->job == job) it = active_writes_.erase(it);
		else ++it;
	}
	return all_ok;
}

void App::cleanup_read_temps(int role)
{
	for (auto it = reads_after_job_.begin(); it != reads_after_job_.end();) {
		if (it->role != role) {
			++it;
			continue;
		}
		for (const std::wstring &f : it->files) delete_file(f);
		remove_empty_dir(it->temp_dir);
		it = reads_after_job_.erase(it);
	}
}

// the lines of the log as a text file (UTF-8)
bool App::save_log(const std::wstring &path) const
{
	std::string out;
	for (const auto &l : log_) out += narrow(l) + "\r\n";
	FILE *f = open_file(path, L"wb");
	if (!f) return false;
	const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
	return fclose(f) == 0 && ok;
}

void App::open_log()
{
	if (log_open_) return;
	log_open_ = true;
	update_menu();
	layout();
	invalidate();
}

// ---- the tool engine

bool App::start_tool(const std::string &commands, const std::wstring &label, JobFiles *files)
{
	if (queued_book_conflict(commands, 2)) {
		message(lang::t("err.book_save_conflict"), MB_ICONWARNING);
		return false;
	}
	if (tool_busy_) {
		message(lang::t("tool.busy"), MB_ICONINFORMATION);
		return false;
	}
	if (!engine_files_ok(kind_, files)) return false;
	const std::wstring exe = engine_exe();
	EngineSlot &s = eng_[2];
	s.proc.close(0);
	// (a command of the user on the book of the tool engine has the book the engine makes)
	const auto nb = nobook_args(L"nobook-tool.dat", !has_book_command(commands));
	if (!nb) {
		log(lang::f("err.engine_name", {temp_dir_}));
		return false;
	}
	const auto common = engine_args();
	if (!common) return false;
	const std::wstring args = *common + *nb;
	++s.generation;
	s.lost = false;
	std::wstring err;
	s.alive = s.proc.start(exe, args, engine_dir(), hwnd_, WM_ENGINE, engine_tag(2, s.generation), &err);
	if (!s.alive) {
		log(lang::f("log.start_failed", {exe, err}));
		return false;
	}
	tool_end_id_ = new_id();
	if (files) commit_job_files(2, tool_end_id_, *files);
	std::string out = "mode 3\nsetboard " + game_.now().to_board_string() + "\n" + commands;
	if (!out.ends_with('\n')) out += '\n';
	out += "echo M" + std::to_string(tool_end_id_) + "\n";  // answered when the commands have ended
	tool_busy_ = true;
	tool_label_ = label;
	tool_t0_ = std::chrono::steady_clock::now();
	send(2, out);
	log(lang::f("tool.started", {label, std::to_wstring(level_)}));
	open_log();
	update_menu();
	return true;
}

void App::tool_line(const std::string &line)
{
	if (const int m = echo_marker(line); m >= 0) {
		if (tool_busy_ && m == tool_end_id_) tool_ended(false);
		return;
	}
	if (line.starts_with("ERROR") || line.starts_with("FATAL ERROR") ||
	    (line.starts_with("@save ") && Fields(line).num("ok").value_or(0) == 0)) job_error(2);
	if (line.starts_with("New book")) return;  // the empty book the tool engine makes for itself
	log(lang::t("engine.tool") + L": " + engine_text(line));
}

void App::tool_ended(bool stopped)
{
	const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - tool_t0_).count();
	const int job = std::exchange(tool_end_id_, 0);
	tool_busy_ = false;
	log(lang::f(stopped ? "tool.stopped" : "tool.ended", {tool_label_, std::to_wstring(s / 60), std::to_wstring(s % 60)}));
	eng_[2].proc.close(stopped ? 0 : 2000);
	eng_[2].alive = false;
	if (!finish_moves(2, !stopped, job)) stop_waiting_script(ScriptWait::Tool);
	delete_file(path_join(temp_dir_, L"nobook-tool.dat"));
	update_menu();
	invalidate();
	schedule_script();
}

void App::stop_tool()
{
	if (tool_busy_) tool_ended(true);
}

void App::tool_command(int id)
{
	using lang::t;
	if (id == cmd::ToolStop) {
		stop_tool();
		return;
	}
	JobFiles files;
	std::string c;
	std::wstring label;
	switch (id) {
	case cmd::ToolSolve: {
		const std::wstring f = pick_open(file_filter("filter.obf", L"*.obf").c_str(), t("menu.tool.solve"));
		if (f.empty()) return;
		const auto p = engine_path_or_say(f, FileUse::Read, 2, &files);
		if (!p) return;
		c = "solve " + *p;
		label = L"solve " + file_name(f);
		break;
	}
	case cmd::ToolBench: {
		const auto n = ask_number(hwnd_, t("menu.tool.bench"), t("tool.bench.n"), ini_.get_int("tools", "bench", 10, 1, 100000), 1, 100000, t("tool.bench.note"));
		if (!n) return;
		ini_.set_int("tools", "bench", *n);
		c = "bench " + std::to_string(*n);
		label = engine_text(c);
		break;
	}
	case cmd::ToolCount: {
		std::vector<FormField> f(2);
		f[0].kind = FormField::Choice;
		f[0].label = t("tool.count.kind");
		f[0].choices = {t("tool.count.games"), t("tool.count.positions"), t("tool.count.shapes")};
		f[0].choice = ini_.get_int("tools", "count_kind", 0, 0, 2);
		f[1] = number_field(t("tool.depth"), ini_.get_int("tools", "count_depth", 8, 1, 60), 1, 60, t("tool.depth.note"));
		if (!run_form(hwnd_, t("menu.tool.count"), f)) return;
		ini_.set_int("tools", "count_kind", f[0].choice);
		ini_.set("tools", "count_depth", narrow(f[1].text));
		c = std::string("count ") + (f[0].choice == 1 ? "positions " : f[0].choice == 2 ? "shapes " : "games ") + narrow(f[1].text);
		label = engine_text(c);
		break;
	}
	case cmd::ToolPerft: {
		const auto n = ask_number(hwnd_, t("menu.tool.perft"), t("tool.depth"), ini_.get_int("tools", "perft", 8, 1, 60), 1, 60, t("tool.depth.note"));
		if (!n) return;
		ini_.set_int("tools", "perft", *n);
		c = "perft " + std::to_string(*n);
		label = engine_text(c);
		break;
	}
	case cmd::ToolEstimate: {
		const auto n = ask_number(hwnd_, t("menu.tool.estimate"), t("tool.estimate.n"), ini_.get_int("tools", "estimate", 1000, 1, 100000000), 1, 100000000);
		if (!n) return;
		ini_.set_int("tools", "estimate", *n);
		c = "estimate " + std::to_string(*n);
		label = engine_text(c);
		break;
	}
	default: return;
	}
	start_tool(c, label, &files);
}

// ---- the base commands (files of games), on the tool engine

void App::base_command(int id)
{
	using lang::t;
	JobFiles files;
	const std::wstring games = file_filter("filter.games", kGames);
	auto pick_in = [&](const std::wstring &title) -> std::wstring { return pick_open(games.c_str(), title); };
	auto pick_out = [&](const std::wstring &title, const std::wstring &in, const wchar_t *pat, const char *fkey,
	                    const wchar_t *ext) -> std::wstring {
		const std::wstring flt = file_filter(fkey, pat);
		const std::wstring f = pick_save(flt.c_str(), ext, L"", title);
		if (f.empty()) return {};
		if (same_file(f, in)) {
			message(t("base.same_file"), MB_ICONWARNING);
			return {};
		}
		return f;
	};
	auto empties = [&](const std::wstring &title) {
		if (number_hook_) return number_hook_(title);
		return ask_number(hwnd_, title, t("base.empties"), ini_.get_int("tools", "base_empties", 24, 0, 60), 0, 60, t("base.empties.note"));
	};
	auto rewrites = [&](const std::wstring &f) {
		return message(lang::f("base.rewrites", {f}), MB_OKCANCEL | MB_ICONWARNING) == IDOK;
	};
	std::string c;
	switch (id) {
	case cmd::BaseConvert:
	case cmd::BaseUnique: {
		const std::wstring title = t(id == cmd::BaseConvert ? "menu.base.convert" : "menu.base.unique");
		const std::wstring in = pick_in(title);
		if (in.empty()) return;
		const std::wstring out = pick_out(title, in, kGames, "filter.games", L"txt");
		if (out.empty()) return;
		const auto pin = engine_path_or_say(in, FileUse::Read, 2, &files);
		if (!pin) return;
		const auto pout = engine_path_or_say(out, FileUse::Replace, 2, &files);
		if (!pout) return;
		c = std::string(id == cmd::BaseConvert ? "base convert " : "base unique ") + *pin + " " + *pout;
		break;
	}
	case cmd::BaseCompare: {
		const std::wstring a = pick_in(t("menu.base.compare"));
		if (a.empty()) return;
		const std::wstring b = pick_in(t("menu.base.compare"));
		if (b.empty()) return;
		const auto pa = engine_path_or_say(a, FileUse::Read, 2, &files);
		if (!pa) return;
		const auto pb = engine_path_or_say(b, FileUse::Read, 2, &files);
		if (!pb) return;
		c = "base compare " + *pa + " " + *pb;
		break;
	}
	case cmd::BaseCheck:
	case cmd::BaseCorrect: {
		const std::wstring title = t(id == cmd::BaseCheck ? "menu.base.check" : "menu.base.correct");
		const std::wstring in = pick_in(title);
		if (in.empty()) return;
		const auto n = empties(title);
		if (!n) return;
		ini_.set_int("tools", "base_empties", *n);
		if (id == cmd::BaseCorrect && !rewrites(in)) return;
		const auto pin = engine_path_or_say(in, id == cmd::BaseCorrect ? FileUse::Rewrite : FileUse::Read, 2, &files);
		if (!pin) return;
		c = std::string(id == cmd::BaseCheck ? "base check " : "base correct ") + *pin + " " + std::to_string(*n);
		break;
	}
	case cmd::BaseComplete: {
		const std::wstring in = pick_in(t("menu.base.complete"));
		if (in.empty() || !rewrites(in)) return;
		const auto pin = engine_path_or_say(in, FileUse::Rewrite, 2, &files);
		if (!pin) return;
		c = "base complete " + *pin;
		break;
	}
	case cmd::BaseProblem:
	case cmd::BaseTofen: {
		const std::wstring title = t(id == cmd::BaseProblem ? "menu.base.problem" : "menu.base.tofen");
		const std::wstring in = pick_in(title);
		if (in.empty()) return;
		const auto n = empties(title);
		if (!n) return;
		ini_.set_int("tools", "base_empties", *n);
		const std::wstring out = id == cmd::BaseProblem ? pick_out(title, in, L"*.obf", "filter.obf", L"obf")
		                                                : pick_out(title, in, L"*.fen;*.txt", "filter.fen", L"fen");
		if (out.empty()) return;
		const auto pin = engine_path_or_say(in, FileUse::Read, 2, &files);
		if (!pin) return;
		const auto pout = engine_path_or_say(out, FileUse::Replace, 2, &files);
		if (!pout) return;
		c = std::string(id == cmd::BaseProblem ? "base problem " : "base tofen ") + *pin + " " + std::to_string(*n) + " " + *pout;
		break;
	}
	default: return;
	}
	start_tool(c, engine_text(c), &files);
}

// ---- the book commands of the menus that run on the main engine (like book learning)

bool App::book_job(int id, std::string *command, std::wstring *warning, JobFiles *files)
{
	using lang::t;
	const std::string xy = " " + std::to_string(loss_x_) + " " + std::to_string(loss_y_);
	const std::wstring books = file_filter("filter.books", kBooks), texts = file_filter("filter.text", L"*.txt");
	switch (id) {
	case cmd::LearnCorrect: *command = "book correct"; return true;
	case cmd::LearnLeafRecalc1: *command = "book leaf recalculate" + xy; return true;
	case cmd::LearnLeafRecalc2: *command = "book leaf recalculate2" + xy; return true;
	case cmd::LearnLeafRecalc3: *command = "book leaf recalculate3" + xy; return true;
	case cmd::LearnLeafRecalc4: *command = "book leaf recalculate4" + xy; return true;
	case cmd::LearnMerge: {
		const std::wstring f = pick_open(books.c_str(), t("menu.learn.merge"));
		if (f.empty()) return false;
		auto p = engine_path_or_say(f, FileUse::Read, 0, files);
		if (!p) return false;
		*command = "book merge " + *p;
		*warning = t("warn.merge");
		return true;
	}
	case cmd::LearnSubtree:
		*command = "book subtree";
		*warning = t("warn.subtree") + L"\n" + t("warn.book_replaced");
		return true;
	case cmd::LearnPrune:
		*command = "book prune";
		*warning = t("warn.prune") + L"\n" + t("warn.book_replaced");
		return true;
	case cmd::LearnExport:
	case cmd::LearnExtract: {
		const bool ex = id == cmd::LearnExport;
		const std::wstring flt = ex ? texts : file_filter("filter.games", kGames);
		const std::wstring f = pick_save(flt.c_str(), L"txt", ex ? L"book-export.txt" : L"book-lines.txt",
		                                 t(ex ? "menu.learn.export" : "menu.learn.extract"));
		if (f.empty()) return false;
		if (const auto why = book_conflict(f, true); !why.empty()) {
			message(why, MB_ICONWARNING);
			return false;
		}
		// (the file confirmed to be replaced stays until the job has ended well: the engine writes a new one)
		auto p = engine_path_or_say(f, FileUse::Replace, 0, files);
		if (!p) return false;
		if (ex) (files ? files->moves : moves_after_job_).back().book_text = true;
		*command = std::string(ex ? "book export " : "book extract ") + *p;
		return true;
	}
	case cmd::LearnImport: {
		const std::wstring f = pick_open(texts.c_str(), t("menu.learn.import"));
		if (f.empty()) return false;
		auto p = engine_path_or_say(f, FileUse::Read, 0, files);
		if (!p) return false;
		*command = "book import " + *p;
		*warning = t("warn.import") + L"\n" + t("warn.book_replaced");
		return true;
	}
	case cmd::BookNewEmpty: {
		std::vector<FormField> f(2);
		f[0] = number_field(t("booknew.level"), level_, 1, 60);
		f[1] = number_field(t("booknew.depth"), 36, 1, 60);
		if (!run_form(hwnd_, t("menu.book.new"), f)) return false;
		*command = "book new " + narrow(f[0].text) + " " + narrow(f[1].text);
		*warning = t("warn.new") + L"\n" + t("warn.book_replaced");
		return true;
	}
	case cmd::BookSave: *command = "book save"; return true;
	case cmd::BookSaveAs: {
		const std::wstring f = pick_save(books.c_str(), L"dat", L"book-copy.dat", t("menu.book.save_as"));
		if (f.empty()) return false;
		if (const auto why = book_conflict(f); !why.empty()) {
			message(why, MB_ICONWARNING);
			return false;
		}
		if (same_file(f, book_file())) {
			*command = "book save";
			return true;
		}
		auto p = engine_path_or_say(f, FileUse::Direct, 0, files);
		if (!p) return false;
		*command = "book save " + *p;
		return true;
	}
	case cmd::BookDepth: {
		const auto n = ask_number(hwnd_, t("menu.book.depth"), t("booknew.depth"), 36, 1, 60, t("bookdepth.note"));
		if (!n) return false;
		*command = "book depth " + std::to_string(*n);
		return true;
	}
	case cmd::BookProblem: {
		std::vector<FormField> f(2);
		f[0] = number_field(t("base.empties"), 24, 0, 60);
		f[1] = number_field(t("bookproblem.count"), 10, 1, 100000);
		if (!run_form(hwnd_, t("menu.book.problem"), f)) return false;
		*command = "book problem " + narrow(f[0].text) + " " + narrow(f[1].text);
		return true;
	}
	case cmd::EngineCommand: {
		std::vector<FormField> f(1);
		f[0].kind = FormField::Text;
		f[0].label = t("command.label");
		f[0].text = widen(ini_.get("tools", "last_command"));
		f[0].note = t("command.note");
		if (!run_form(hwnd_, t("menu.engine.command"), f)) return false;
		std::string c = trim(narrow(f[0].text));
		if (c.empty()) return false;
		ini_.set("tools", "last_command", c);
		for (auto &ch : c)
			if (ch == '|') ch = '\n';  // several commands
		const auto e = engine_command(c);  // (typed in UTF-8)
		if (!e) {
			message(t("err.command_letters"), MB_ICONWARNING);
			return false;
		}
		if (prepare_book_commands(*e, command, files)) return true;
		message(t("err.book_save_conflict"), MB_ICONWARNING);
		return false;
	}
	default: return false;
	}
}

}  // namespace ng
