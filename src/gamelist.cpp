#include "gamelist.h"

#include "platform.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <thread>

#include "game.h"

namespace ng {

namespace {

// the order of squares by name: a1 a2 .. a8 b1 ..
constexpr int name_key(int sq) noexcept { return (sq & 7) * 8 + (sq >> 3); }

// the key that makes f5 the first of the four first moves (and orders the other squares in a fixed way)
int orient_key(int sq) noexcept { return symmetric_square(sq, 7); }

// Work over many games is split into parts on threads: each part has at least 65,536 games, at most 8 threads
// (the work of a moment; the engines keep the rest of the CPU).
unsigned parts_for(size_t n)
{
	const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
	return static_cast<unsigned>(std::clamp<size_t>(n / 65536, 1, std::min(8u, hw)));
}

template <class F>
void in_parts(size_t n, unsigned k, F f)
{
	if (k <= 1) {
		f(size_t{0}, n, 0u);
		return;
	}
	std::vector<ng::jthread> threads;
	for (unsigned part = 0; part < k; ++part) threads.emplace_back(f, n * part / k, n * (part + 1) / k, part);
}

std::uint64_t splitmix(std::uint64_t &s) noexcept
{
	std::uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

// plays a move of a game known to be legal (a pass first when the side to move cannot play it there)
void play_known(Position &p, int sq) noexcept
{
	u64 f = flips(p.me(), p.opp(), sq);
	if (!f) {
		p.side ^= 1;
		f = flips(p.me(), p.opp(), sq);
	}
	p.put(sq, f);
}

size_t moves_in(const GameList &l)
{
	size_t n = 0;
	for (size_t i = 0; i < l.size(); ++i) n += l.moves(i).size();
	return n;
}

bool same_game(const GameList &l, size_t a, size_t b)
{
	if (!(l.start(a) == l.start(b))) return false;
	const auto x = l.moves(a), y = l.moves(b);
	return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin());
}

}  // namespace

std::uint32_t GameList::start_id(const Position &p)
{
	const auto [it, added] = start_ids_.try_emplace(p, static_cast<std::uint32_t>(starts_.size()));
	if (added) starts_.push_back(p);
	return it->second;
}

void GameList::add(const Position &start, std::span<const std::uint8_t> moves)
{
	const size_t n = std::min<size_t>(moves.size(), 255);
	// the usual start is looked up first (nearly every game has it)
	const std::uint32_t sid = (!starts_.empty() && starts_[0] == start) ? 0 : start_id(start);
	games_.push_back({static_cast<std::uint32_t>(pool_.size()), sid, static_cast<std::uint8_t>(n)});
	pool_.insert(pool_.end(), moves.begin(), moves.begin() + n);
}

bool GameList::set_moves(size_t i, std::span<const std::uint8_t> moves) noexcept
{
	const Entry &g = games_[i];
	if (moves.size() != g.len) return false;
	std::copy(moves.begin(), moves.end(), pool_.begin() + g.off);
	return true;
}

void GameList::erase(size_t i)
{
	if (i >= games_.size()) return;
	unused_ += games_[i].len;
	games_.erase(games_.begin() + static_cast<std::ptrdiff_t>(i));
	if (unused_ > (1u << 16) && unused_ * 2 > pool_.size()) pack();
}

void GameList::append(GameList &&other)
{
	if (games_.empty()) {
		*this = std::move(other);
		other.clear();
		return;
	}
	// room for all at once (growing the buffers game by game makes them up to twice as large as needed)
	size_t moves = 0;
	for (const Entry &e : other.games_) moves += e.len;
	games_.reserve(games_.size() + other.games_.size());
	pool_.reserve(pool_.size() + moves);
	// the starts are numbered as add() numbers them: when a game first has them
	constexpr std::uint32_t kNone = 0xFFFFFFFFu;
	std::vector<std::uint32_t> ids(other.starts_.size(), kNone);
	for (const Entry &e : other.games_) {
		if (ids[e.start] == kNone) ids[e.start] = (!starts_.empty() && starts_[0] == other.starts_[e.start]) ? 0 : start_id(other.starts_[e.start]);
		games_.push_back({static_cast<std::uint32_t>(pool_.size()), ids[e.start], e.len});
		pool_.insert(pool_.end(), other.pool_.begin() + e.off, other.pool_.begin() + e.off + e.len);
	}
	other.clear();
}

void GameList::clear()
{
	std::vector<Entry>().swap(games_);
	std::vector<std::uint8_t>().swap(pool_);
	std::vector<Position>().swap(starts_);
	std::unordered_map<Position, std::uint32_t, StartHash>().swap(start_ids_);
	unused_ = 0;
}

void GameList::reserve(size_t games, size_t moves)
{
	games_.reserve(games_.size() + games);
	pool_.reserve(pool_.size() + moves);
}

void GameList::reorder(const std::vector<std::uint32_t> &order)
{
	// the moves are copied in the new order too: the work after a sort or a shuffle reads the games one after the
	// other (with the moves left in their places, joining, scattering and cutting a shuffled list of 1,000,000 games
	// took 3 to 70 times as long)
	std::vector<Entry> games;
	std::vector<std::uint8_t> pool;
	games.reserve(order.size());
	size_t total = 0;
	for (const auto i : order) total += games_[i].len;
	pool.reserve(total);
	for (const auto i : order) {
		const Entry &e = games_[i];
		games.push_back({static_cast<std::uint32_t>(pool.size()), e.start, e.len});
		pool.insert(pool.end(), pool_.begin() + e.off, pool_.begin() + e.off + e.len);
	}
	games_ = std::move(games);
	pool_ = std::move(pool);
	unused_ = 0;
}

void GameList::pack()
{
	std::vector<std::uint8_t> pool;
	pool.reserve(pool_.size() - unused_);
	for (Entry &g : games_) {
		const auto off = static_cast<std::uint32_t>(pool.size());
		pool.insert(pool.end(), pool_.begin() + g.off, pool_.begin() + g.off + g.len);
		g.off = off;
	}
	pool_ = std::move(pool);
	unused_ = 0;
}

size_t GameList::bytes() const noexcept
{
	return games_.capacity() * sizeof(Entry) + pool_.capacity() + starts_.capacity() * sizeof(Position);
}

bool parse_list_line(std::string_view line, Position *start, std::vector<std::uint8_t> *moves, bool *cut, const Position &usual)
{
	*start = usual;
	moves->clear();
	*cut = false;
	size_t i = 0;
	while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
	if (i >= line.size() || line[i] == '#' || line[i] == '%') return false;
	std::string_view rest = line.substr(i);
	bool board = false;
	if (rest.size() >= 64) {
		u64 b = 0, w = 0;
		board = true;
		for (int k = 0; k < 64 && board; ++k) {
			const char c = rest[k];
			if (c == 'X' || c == 'x' || c == '*') b |= 1ULL << k;
			else if (c == 'O' || c == 'o') w |= 1ULL << k;
			else if (c != '-' && c != '.') board = false;
		}
		if (board && std::popcount(b | w) >= 4) {
			size_t k = 64;
			while (k < rest.size() && (rest[k] == ' ' || rest[k] == '\t')) ++k;
			int side = kBlack;
			if (k < rest.size() && (rest[k] == 'O' || rest[k] == 'o')) side = kWhite, ++k;
			else if (k < rest.size() && (rest[k] == 'X' || rest[k] == 'x' || rest[k] == '*')) ++k;
			*start = Position{b, w, side};
			rest = rest.substr(k);
		} else {
			board = false;
		}
	}
	// coordinates: ASCII text is read here directly (the same rules as parse_moves), other text by parse_moves
	thread_local std::vector<int> coords;
	coords.clear();
	if (std::all_of(rest.begin(), rest.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) {
		auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
		for (size_t k = 0; k + 1 < rest.size(); ++k) {
			const char c = lower(rest[k]), r = rest[k + 1];
			if (c < 'a' || c > 'h' || r < '1' || r > '8') continue;
			if (k > 0 && lower(rest[k - 1]) >= 'a' && lower(rest[k - 1]) <= 'z') continue;  // inside a word
			if (k + 2 < rest.size() && rest[k + 2] >= '0' && rest[k + 2] <= '9') continue;    // part of a number
			coords.push_back((r - '1') * 8 + (c - 'a'));
			++k;
		}
	} else {
		coords = parse_moves(rest).moves;
	}
	if (coords.empty() && !board) return false;
	Position p = *start;
	for (const int sq : coords) {
		// a move that turns discs is legal; one that does not is legal only after a forced pass (the side to move
		// has no move at all), so the list of moves is made only then
		u64 f = flips(p.me(), p.opp(), sq);
		if (!f && legal_moves(p.me(), p.opp()) == 0) {
			p.side ^= 1;
			f = flips(p.me(), p.opp(), sq);
		}
		if (!f) {
			*cut = true;
			break;
		}
		p.put(sq, f);
		moves->push_back(static_cast<std::uint8_t>(sq));
	}
	return true;
}

// the line of a game, after what `out` has
static void add_list_line(std::string &out, const Position &start, std::span<const std::uint8_t> moves)
{
	if (!(start == Position{})) {
		out += start.to_board_string();
		out += ';';
	}
	const size_t at = out.size();
	out.resize(at + moves.size() * 2);
	char *p = out.data() + at;
	for (const auto m : moves) {
		if (m < 64) {  // (as square_name)
			*p++ = static_cast<char>('a' + (m & 7));
			*p++ = static_cast<char>('1' + (m >> 3));
		} else {
			const std::string s = square_name(m);
			p = std::copy(s.begin(), s.end(), p);
		}
	}
}

std::string list_line(const Position &start, std::span<const std::uint8_t> moves)
{
	std::string s;
	add_list_line(s, start, moves);
	return s;
}

namespace {

// reads the lines of text (whole lines; the last one may lack its end)
void take_lines(std::string_view text, GameList &list, ListReadStats &st, ng::stop_token stop, const Position &usual)
{
	Position start;
	std::vector<std::uint8_t> moves;
	size_t i = 0, n = 0;
	while (i < text.size()) {
		if ((n++ & 1023) == 0 && stop.stop_requested()) {  // (first before any line)
			st.cancelled = true;
			return;
		}
		size_t e = text.find('\n', i);
		if (e == std::string_view::npos) e = text.size();
		std::string_view line = text.substr(i, e - i);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		bool cut = false;
		if (parse_list_line(line, &start, &moves, &cut, usual)) {
			++st.lines;
			list.add(start, moves);
			++st.games;
			if (cut) ++st.cut;
		}
		i = e + 1;
	}
}

// A block of whole lines read in parts on threads (cut at line ends), the games added to `list` in their order.
void take_block(std::string_view text, GameList &list, ListReadStats &st, ng::stop_token stop, const Position &usual)
{
	// a part per 512 KB of text (about 4,000 games), at most 8
	const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
	const unsigned k = static_cast<unsigned>(std::clamp<size_t>(text.size() >> 19, 1, std::min(8u, hw)));
	if (k <= 1) {
		take_lines(text, list, st, stop, usual);
		return;
	}
	std::vector<size_t> cut(k + 1, text.size());
	cut[0] = 0;
	for (unsigned p = 1; p < k; ++p) {
		const size_t e = text.find('\n', std::max(cut[p - 1], text.size() * p / k));
		cut[p] = e == std::string_view::npos ? text.size() : e + 1;
	}
	struct Part {
		GameList list;
		ListReadStats st;
	};
	std::vector<Part> parts(k);
	{
		std::vector<ng::jthread> threads;
		for (unsigned p = 0; p < k; ++p)
			threads.emplace_back([&, p] {
				const std::string_view t = text.substr(cut[p], cut[p + 1] - cut[p]);
				parts[p].list.reserve(t.size() / 100, t.size() / 2);
				take_lines(t, parts[p].list, parts[p].st, stop, usual);
			});
	}
	for (Part &pt : parts) {
		for (size_t i = 0; i < pt.list.size(); ++i) list.add(pt.list.start(i), pt.list.moves(i));
		st.lines += pt.st.lines;
		st.games += pt.st.games;
		st.cut += pt.st.cut;
		st.cancelled = st.cancelled || pt.st.cancelled;
		pt.list.clear();
	}
}

}  // namespace

ListReadStats read_list_text(std::string_view text, GameList &list, ng::stop_token stop, const Position &usual)
{
	ListReadStats st;
	st.opened = true;
	take_block(text, list, st, stop, usual);
	return st;
}

ListReadStats read_list(const std::wstring &path, GameList &list, ng::stop_token stop, const Position &usual)
{
	ListReadStats st;
	FILE *f = open_file(path, L"rb");
	if (!f) return st;
	st.opened = true;
	// room for the games at once: two letters a move; a full game is about 120 letters
	if (seek64(f, 0, SEEK_END) == 0) {
		const long long size = tell64(f);
		const long long reserved = std::min(size, 4LL << 20);
		if (reserved > 0) list.reserve(static_cast<size_t>(reserved / 100), static_cast<size_t>(reserved / 2));
		seek64(f, 0, SEEK_SET);
	}
	// blocks of 4 MB read after the rest of the block before: the whole lines are read on threads
	constexpr size_t kBlock = 4u << 20;
	std::string text;
	bool first = true, skipping_comment = false;
	while (!st.cancelled) {
		if (stop.stop_requested()) {
			st.cancelled = true;
			break;
		}
		const size_t had = text.size();
		text.resize(had + kBlock);
		const size_t n = fread(text.data() + had, 1, kBlock, f);
		text.resize(had + n);
		if (n == 0) break;
		if (first && text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
		first = false;
		if (skipping_comment) {
			const size_t next = text.find('\n');
			if (next == std::string::npos) {
				text.clear();
				continue;
			}
			text.erase(0, next + 1);
			skipping_comment = false;
		}
		const size_t end = text.rfind('\n');
		if (end == std::string::npos) {
			if (text.size() >= 2 * kBlock) {
				const auto start = text.find_first_not_of(" \t\r");
				if (start == std::string::npos || text[start] == '#' || text[start] == '%') {
					skipping_comment = start != std::string::npos;
					text.clear();
				} else {
					st.failed = true;  // a single game line exceeds the supported input size
					break;
				}
			}
			continue;
		}
		take_block(std::string_view(text).substr(0, end + 1), list, st, stop, usual);
		text.erase(0, end + 1);
	}
	// (fread gives 0 at the end of the file and when it cannot read: an error is not taken for the end)
	if (ferror(f)) st.failed = true;
	if (!st.cancelled && !st.failed && !text.empty()) take_block(text, list, st, stop, usual);
	fclose(f);
	return st;
}

namespace {

bool write_list_to(FILE *f, const GameList &list)
{
	std::string out;
	out.reserve((1u << 20) + (1u << 12));
	bool ok = true;
	for (size_t i = 0; i < list.size() && ok; ++i) {
		add_list_line(out, list.start(i), list.moves(i));
		out += "\r\n";
		if (out.size() > (1u << 20)) {
			ok = fwrite(out.data(), 1, out.size(), f) == out.size();
			out.clear();
		}
	}
	if (ok && !out.empty()) ok = fwrite(out.data(), 1, out.size(), f) == out.size();
	if (fflush(f) != 0) ok = false;
	return fclose(f) == 0 && ok;
}

}  // namespace

bool write_list(const std::wstring &path, const GameList &list)
{
	const std::wstring tmp = path + L".part" + std::to_wstring(process_id());
	FILE *f = open_file(tmp, L"wb");
	if (!f) return false;
	if (write_list_to(f, list) && move_file(tmp, path)) return true;
	delete_file(tmp);
	return false;
}

// Shorter games first, then by the moves in the order of their names; the same games keep their order. Each game
// gets a key of its length and first 7 moves (most comparisons end there); the parts are sorted on threads and
// merged.
void sort_list(GameList &list)
{
	const size_t n = list.size();
	struct Item {
		std::uint64_t key;
		std::uint32_t index;
	};
	std::vector<Item> items(n);
	in_parts(n, parts_for(n), [&](size_t b, size_t e, unsigned) {
		for (size_t i = b; i < e; ++i) {
			const auto m = list.moves(i);
			std::uint64_t key = static_cast<std::uint64_t>(m.size()) << 56;
			for (size_t k = 0; k < 7 && k < m.size(); ++k) key |= static_cast<std::uint64_t>(name_key(m[k])) << (48 - 8 * k);
			items[i] = {key, static_cast<std::uint32_t>(i)};
		}
	});
	auto less = [&](const Item &a, const Item &b) {
		if (a.key != b.key) return a.key < b.key;
		const auto x = list.moves(a.index), y = list.moves(b.index);
		for (size_t k = 7; k < x.size(); ++k)
			if (x[k] != y[k]) return name_key(x[k]) < name_key(y[k]);
		return a.index < b.index;
	};
	const unsigned k = parts_for(n);
	std::vector<size_t> cut(k + 1);
	for (unsigned p = 0; p <= k; ++p) cut[p] = n * p / k;
	in_parts(n, k, [&](size_t b, size_t e, unsigned) { std::sort(items.begin() + b, items.begin() + e, less); });
	// the sorted parts merged two by two
	for (unsigned w = 1; w < k; w *= 2)
		for (unsigned p = 0; p + w < k; p += 2 * w)
			std::inplace_merge(items.begin() + cut[p], items.begin() + cut[p + w], items.begin() + cut[std::min(k, p + 2 * w)], less);
	std::vector<std::uint32_t> order(n);
	for (size_t i = 0; i < n; ++i) order[i] = items[i].index;
	std::vector<Item>().swap(items);  // freed before the moves are copied in the new order
	list.reorder(order);
}

size_t unique_list(GameList &list)
{
	const size_t n = list.size();
	std::vector<std::uint32_t> order(n);
	std::iota(order.begin(), order.end(), 0u);
	auto less = [&](std::uint32_t a, std::uint32_t b) {
		const Position &sa = list.start(a), &sb = list.start(b);
		if (!(sa == sb)) {
			if (sa.black != sb.black) return sa.black < sb.black;
			if (sa.white != sb.white) return sa.white < sb.white;
			return sa.side < sb.side;
		}
		const auto x = list.moves(a), y = list.moves(b);
		if (x.size() != y.size()) return x.size() < y.size();
		const int c = std::memcmp(x.data(), y.data(), x.size());
		if (c) return c < 0;
		return a < b;
	};
	std::sort(order.begin(), order.end(), less);
	std::vector<char> keep(n, 1);
	for (size_t k = 1; k < n; ++k)
		if (same_game(list, order[k - 1], order[k])) keep[order[k]] = 0;  // the first (smaller index) stays
	std::vector<std::uint32_t> kept;
	kept.reserve(n);
	for (size_t i = 0; i < n; ++i)
		if (keep[i]) kept.push_back(static_cast<std::uint32_t>(i));
	const size_t removed = n - kept.size();
	if (removed) list.reorder(kept);
	return removed;
}

void truncate_list(GameList &list, int n)
{
	const size_t keep = static_cast<size_t>(std::max(0, n));
	size_t moves = 0;  // (the moves kept: not the games times n, which may be far more)
	for (size_t i = 0; i < list.size(); ++i) moves += std::min(list.moves(i).size(), keep);
	GameList out;
	out.reserve(list.size(), moves);
	for (size_t i = 0; i < list.size(); ++i) {
		const auto m = list.moves(i);
		out.add(list.start(i), m.first(std::min(m.size(), keep)));
	}
	list = std::move(out);
}

void shuffle_list(GameList &list, std::uint64_t seed)
{
	std::vector<std::uint32_t> order(list.size());
	std::iota(order.begin(), order.end(), 0u);
	std::uint64_t s = seed;
	for (size_t i = order.size(); i > 1; --i) {
		const size_t j = static_cast<size_t>(splitmix(s) % i);
		std::swap(order[i - 1], order[j]);
	}
	list.reorder(order);
}

unsigned symmetries_of(const Position &p) noexcept
{
	// a symmetry maps the halves of the board onto each other: the left and right halves (mirror, 180 degrees,
	// 90 degrees), the top and bottom halves (mirror, 180, 90), or the two sides of a diagonal hold as many discs.
	// When none do (nearly every position after the first moves), the position has no symmetry.
	constexpr u64 kLeft = 0x0f0f0f0f0f0f0f0fULL, kTop = 0x00000000ffffffffULL;
	const u64 occ = p.black | p.white;
	{
		// the two sides of the a1-h8 diagonal (x > y, x < y) and of the a8-h1 diagonal (x + y < 7, x + y > 7)
		struct Halves {
			u64 above = 0, below = 0, anti_lo = 0, anti_hi = 0;
		};
		static constexpr Halves tri = [] {
			Halves m;
			for (int sq = 0; sq < 64; ++sq) {
				const int x = sq & 7, y = sq >> 3;
				if (x > y) m.above |= 1ULL << sq;
				if (x < y) m.below |= 1ULL << sq;
				if (x + y < 7) m.anti_lo |= 1ULL << sq;
				if (x + y > 7) m.anti_hi |= 1ULL << sq;
			}
			return m;
		}();
		const bool lr_eq = std::popcount(occ & kLeft) == std::popcount(occ & ~kLeft);
		const bool tb_eq = std::popcount(occ & kTop) == std::popcount(occ & ~kTop);
		const bool d_eq = std::popcount(occ & tri.above) == std::popcount(occ & tri.below);
		const bool a_eq = std::popcount(occ & tri.anti_lo) == std::popcount(occ & tri.anti_hi);
		if (!lr_eq && !tb_eq && !d_eq && !a_eq) return 1;
	}
	// the occupied squares (the 7 images from 3 transforms and byte swaps), then the black discs
	const u64 lr = symmetric(occ, 1), t = symmetric(occ, 4), tlr = symmetric(t, 1);
	const u64 img[8] = {occ, lr, std::byteswap(occ), std::byteswap(lr), t, tlr, std::byteswap(t), std::byteswap(tlr)};
	unsigned bits = 1;
	for (int s = 1; s < 8; ++s)
		if (img[s] == occ && symmetric(p.black, s) == p.black) bits |= 1u << s;
	return bits;
}

namespace {

// plays the moves into `out`, choosing at each symmetric position a symmetry with `pick` (bits of the
// symmetries, the position, the move as it is now) -> the symmetry to apply to the rest
template <class Pick>
void reoriented_into(const Position &start, std::span<const std::uint8_t> moves, Pick pick, std::vector<std::uint8_t> &out)
{
	std::array<std::uint8_t, 64> map;
	for (int i = 0; i < 64; ++i) map[i] = static_cast<std::uint8_t>(i);
	out.clear();
	Position p = start;
	for (const auto m : moves) {
		// a move that turns nothing for the side to move comes after a forced pass (a symmetry keeping the
		// position keeps that too); no list of legal moves is needed for a game read in
		int t = map[m];
		u64 f = flips(p.me(), p.opp(), t);
		if (!f) {
			p.side ^= 1;
			f = flips(p.me(), p.opp(), t);
		}
		const unsigned sym = symmetries_of(p);
		if (sym != 1) {
			const int s = pick(sym, p, t);
			if (s) {
				for (auto &x : map) x = static_cast<std::uint8_t>(symmetric_square(x, s));
				t = map[m];
				f = flips(p.me(), p.opp(), t);
			}
		}
		if (!f) break;  // not a game of legal moves (cannot happen for a list read in)
		out.push_back(static_cast<std::uint8_t>(t));
		p.put(t, f);
	}
}

// the first form of a move among the symmetries keeping the position (f5 first)
int normal_pick(unsigned sym, int t)
{
	int best = 0, key = orient_key(t);
	for (int s = 1; s < 8; ++s)
		if ((sym >> s) & 1) {
			const int k = orient_key(symmetric_square(t, s));
			if (k < key) {
				key = k;
				best = s;
			}
		}
	return best;
}

// the pick of reoriented_into for the normal orientation
constexpr auto kNormalPick = [](unsigned sym, const Position &, int t) { return normal_pick(sym, t); };

// one of the symmetries in `sym`, drawn with r
int drawn_pick(unsigned sym, std::uint64_t r)
{
	int k = static_cast<int>(r % static_cast<unsigned>(std::popcount(sym)));
	for (int s = 0; s < 8; ++s)
		if ((sym >> s) & 1 && k-- == 0) return s;
	return 0;
}

// The moves of every game made again by `make(i, out)` and written over the old ones, in parts on threads: an
// orientation keeps every move, so no second list is made. False when stopped (the games done before the stop keep
// their new moves: the same games, turned).
template <class Make>
bool rewrite(GameList &list, ng::stop_token stop, Make make)
{
	const size_t n = list.size();
	std::atomic<bool> stopped{false};
	in_parts(n, parts_for(n), [&](size_t b, size_t e, unsigned) {
		std::vector<std::uint8_t> buf;
		buf.reserve(64);
		for (size_t i = b; i < e; ++i) {
			if ((i & 4095) == 0 && (stop.stop_requested() || stopped)) {
				stopped = true;
				return;
			}
			make(i, buf);
			list.set_moves(i, buf);  // (a game of moves that are not legal keeps its moves: not in a list read in)
		}
	});
	return !stopped;
}

}  // namespace

std::vector<std::uint8_t> normalized_moves(const Position &start, std::span<const std::uint8_t> moves)
{
	std::vector<std::uint8_t> out;
	reoriented_into(start, moves, kNormalPick, out);
	return out;
}

std::vector<std::uint8_t> scattered_moves(const Position &start, std::span<const std::uint8_t> moves,
                                          std::mt19937_64 &rng, int sides)
{
	std::vector<std::uint8_t> out;
	reoriented_into(start, moves, [&](unsigned sym, const Position &p, int) {
		return (sides >> p.side) & 1 ? drawn_pick(sym, rng()) : 0;
	}, out);
	return out;
}

void normalize_list(GameList &list, ng::stop_token stop)
{
	rewrite(list, stop, [&](size_t i, std::vector<std::uint8_t> &out) {
		reoriented_into(list.start(i), list.moves(i), kNormalPick, out);
	});
}

void scatter_list(GameList &list, std::uint64_t seed, int sides, ng::stop_token stop)
{
	// every game draws from its own numbers (the seed and its place): the same list whatever the threads
	rewrite(list, stop, [&](size_t i, std::vector<std::uint8_t> &out) {
		std::uint64_t r = seed ^ (static_cast<std::uint64_t>(i) * 0xD1B54A32D192ED03ULL);
		reoriented_into(list.start(i), list.moves(i), [&](unsigned sym, const Position &p, int) {
			return (sides >> p.side) & 1 ? drawn_pick(sym, splitmix(r)) : 0;
		}, out);
	});
}

std::vector<ListHit> search_list(const GameList &list, const Position &target, bool symmetries, ng::stop_token stop)
{
	const int td = std::popcount(target.black | target.white);
	Position ts[8];
	const int ns = symmetries ? 8 : 1;
	for (int s = 0; s < ns; ++s) ts[s] = symmetric(target, s);
	auto match = [&](const Position &q) {
		for (int s = 0; s < ns; ++s)
			if (q == ts[s]) return s;
		return -1;
	};
	const unsigned k = parts_for(list.size());
	std::vector<std::vector<ListHit>> found(k);
	in_parts(list.size(), k, [&](size_t b, size_t e, unsigned part) {
		for (size_t i = b; i < e; ++i) {
			if ((i & 4095) == 0 && stop.stop_requested()) break;
			const Position &st = list.start(i);
			// a move adds one disc: the position can only be after this number of moves
			const int kk = td - std::popcount(st.black | st.white);
			const auto mv = list.moves(i);
			if (kk < 0 || kk > static_cast<int>(mv.size())) continue;
			Position p = st;
			for (int j = 0; j < kk; ++j) play_known(p, mv[j]);
			int m = match(p);
			if (m < 0 && p.must_pass()) m = match(p.play(kPass));
			if (m >= 0) found[part].push_back({static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(kk), static_cast<std::uint8_t>(m)});
		}
	});
	std::vector<ListHit> hits;
	for (auto &f : found) hits.insert(hits.end(), f.begin(), f.end());
	return hits;
}

}  // namespace ng
