#include "analysis.h"

#include <bit>
#include <charconv>
#include <cstdlib>

#include "game.h"

namespace ng {

MoveEval *PosInfo::find(int sq)
{
	for (auto &m : moves)
		if (m.sq == sq) return &m;
	return nullptr;
}

const MoveEval *PosInfo::find(int sq) const
{
	for (const auto &m : moves)
		if (m.sq == sq) return &m;
	return nullptr;
}

void PosInfo::reset_book()
{
	// the values of the search and of the other engine (compare mode) stay
	for (auto &m : moves) {
		MoveEval keep = std::move(m);
		m = MoveEval{};
		m.sq = keep.sq;
		m.searched = keep.searched;
		m.score = keep.score;
		m.score_100 = keep.score_100;
		m.depth = keep.depth;
		m.selectivity = keep.selectivity;
		m.bound = keep.bound;
		m.pv = std::move(keep.pv);
		m.cmp_searched = keep.cmp_searched;
		m.cmp_score = keep.cmp_score;
		m.cmp_score_100 = keep.cmp_score_100;
		m.cmp_depth = keep.cmp_depth;
		m.cmp_selectivity = keep.cmp_selectivity;
		m.cmp_bound = keep.cmp_bound;
	}
	book_preview_id = 0;
	book_params.clear();
	book_begun = book_done = book_peeked = values_done = in_book = count_done = book_failed = false;
	levels_done = false;
	levels.clear();
	levels_positions = -1;
	best_done = best_error = false;
	best_lines = best_ends = best_incomplete = best_incomplete_ends = -1;
}

void PosInfo::reset_book_params()
{
	// the parts of the answer of book moveinfo that come of the settings (the stages and their base, the umigame
	// numbers); the values of the book, the counts, the levels and the best lines stay
	for (auto &m : moves) {
		m.book_row = false;
		m.stage = -1;
		m.missing = -1;
		m.has_link = false;
		m.link = 0;
		m.umi_known = m.umi_none = false;
		m.umi_exact = true;
		m.umi_black = m.umi_white = -1;
	}
	book_begun = book_done = book_failed = false;
}

bool PosInfo::set_book_params(const std::string &params)
{
	if (book_params == params) return false;
	reset_book_params();
	book_params = params;
	return true;
}

void PosInfo::reset_search()
{
	for (auto &m : moves) {
		m.searched = false;
		m.score = m.depth = 0;
		m.score_100.reset();
		m.selectivity = 100;
		m.bound = 0;
		m.pv.clear();
	}
	search_level = 0;
	search_done = false;
	reset_compare();
}

void PosInfo::reset_compare()
{
	for (auto &m : moves) {
		m.cmp_searched = false;
		m.cmp_score = m.cmp_depth = 0;
		m.cmp_score_100.reset();
		m.cmp_selectivity = 100;
		m.cmp_bound = 0;
	}
	cmp_level = 0;
	cmp_done = false;
}

static PosInfo new_info(const Position &p)
{
	PosInfo info;
	u64 m = p.moves();
	if (m == 0) {
		if (!p.game_over()) info.moves.push_back(MoveEval{.sq = kPass});
	}
	while (m) {
		MoveEval e;
		e.sq = std::countr_zero(m);
		m &= m - 1;
		info.moves.push_back(std::move(e));
	}
	return info;
}

PosInfo &AnalysisCache::get(const Position &p)
{
	touch();
	const PosKey k = key_of(p);
	auto it = map_.find(k);
	if (it != map_.end()) {
		order_.splice(order_.begin(), order_, it->second.age);
		return it->second.info;
	}
	while (map_.size() >= limit_ && !order_.empty()) {
		map_.erase(order_.back());
		order_.pop_back();
	}
	order_.push_front(k);
	auto &e = map_[k];
	e.info = new_info(p);
	e.age = order_.begin();
	return e.info;
}

PosInfo *AnalysisCache::peek(const Position &p)
{
	auto it = map_.find(key_of(p));
	if (it == map_.end()) return nullptr;
	touch();  // (it may be changed)
	return &it->second.info;
}

const PosInfo *AnalysisCache::peek(const Position &p) const
{
	auto it = map_.find(key_of(p));
	return it == map_.end() ? nullptr : &it->second.info;
}

void AnalysisCache::clear_book()
{
	touch();
	for (auto &[k, e] : map_) e.info.reset_book();
}

void AnalysisCache::clear_partial_compare()
{
	touch();
	for (auto &[k, e] : map_)
		if (!e.info.cmp_done) e.info.reset_compare();
}

void AnalysisCache::clear_search()
{
	touch();
	for (auto &[k, e] : map_) e.info.reset_search();
}

void AnalysisCache::copy_symmetric(const Position &p, int s)
{
	const PosInfo *from = peek(p);
	const Position q = symmetric(p, s);
	if (!from || s == 0 || peek(q)) return;
	PosInfo info = *from;  // copied first: making the new entry may drop the oldest one
	for (auto &m : info.moves) {
		m.sq = symmetric_square(m.sq, s);
		for (auto &x : m.pv) x = symmetric_square(x, s);
	}
	get(q) = std::move(info);
}

Fields::Fields(std::string_view line)
{
	size_t i = 0;
	if (!line.empty() && line[0] == '@') i = 1;
	bool first = true;
	while (i < line.size()) {
		while (i < line.size() && line[i] == ' ') ++i;
		size_t e = line.find(' ', i);
		if (e == std::string_view::npos) e = line.size();
		const std::string_view w = line.substr(i, e - i);
		i = e;
		if (w.empty()) continue;
		if (first) {
			kind_ = w;
			first = false;
			continue;
		}
		const size_t eq = w.find('=');
		if (eq == std::string_view::npos) kv_.emplace_back(w, std::string_view{});
		else kv_.emplace_back(w.substr(0, eq), w.substr(eq + 1));
	}
}

std::optional<std::string_view> Fields::get(std::string_view key) const
{
	for (const auto &[k, v] : kv_)
		if (k == key) return v;
	return std::nullopt;
}

std::optional<long long> Fields::num(std::string_view key) const
{
	const auto v = get(key);
	if (!v || v->empty()) return std::nullopt;
	long long x = 0;
	const char *b = v->data(), *e = v->data() + v->size();
	if (*b == '+') ++b;
	const auto r = std::from_chars(b, e, x);
	if (r.ec != std::errc() || r.ptr != e) return std::nullopt;
	return x;
}

std::optional<HintLine> parse_hint_line(std::string_view line)
{
	std::vector<std::string_view> w;
	for (size_t i = 0; i < line.size();) {
		while (i < line.size() && line[i] == ' ') ++i;
		size_t e = line.find(' ', i);
		if (e == std::string_view::npos) e = line.size();
		if (e > i) w.push_back(line.substr(i, e - i));
		i = e;
	}
	if (w.size() < 3) return std::nullopt;
	HintLine h;
	size_t k = 0;
	auto read_int = [](std::string_view s, int *out) {
		const char *b = s.data(), *e = s.data() + s.size();
		if (b < e && *b == '+') ++b;
		const auto r = std::from_chars(b, e, *out);
		return r.ec == std::errc() && r.ptr == e;
	};
	if (w[0] == "book") {
		h.book = true;
		k = 1;
	} else {
		// depth, "@selectivity%" optional
		const std::string_view d = w[0];
		const size_t at = d.find('@');
		if (!read_int(d.substr(0, at), &h.depth)) return std::nullopt;
		if (at != std::string_view::npos) {
			std::string_view s = d.substr(at + 1);
			if (!s.empty() && s.back() == '%') s.remove_suffix(1);
			if (!read_int(s, &h.selectivity)) return std::nullopt;
		}
		k = 1;
	}
	std::string_view sc = w[k++];
	if (!sc.empty() && (sc[0] == '<' || sc[0] == '>')) {
		h.bound = sc[0];
		sc.remove_prefix(1);
	}
	if (const size_t dot = sc.find('.'); dot != std::string_view::npos) {
		// "+01.62": two decimals. The whole score of the search is its rounding, a half away from 0
		int whole = 0, part = 0;
		const std::string_view d = sc.substr(dot + 1);
		if (d.size() != 2 || d[0] < '0' || d[0] > '9' || !read_int(sc.substr(0, dot), &whole) || !read_int(d, &part)) return std::nullopt;
		const bool minus = sc[0] == '-';  // ("-00.30")
		const int v = std::abs(whole) * 100 + part;
		h.score_100 = minus ? -v : v;
		h.score = minus ? -((v + 50) / 100) : (v + 50) / 100;
	} else if (!read_int(sc, &h.score)) {
		return std::nullopt;
	}
	// the rest: time, nodes, speed, then the moves
	for (; k < w.size(); ++k) {
		const int sq = parse_square(w[k]);
		if (sq != kNoMove) h.pv.push_back(sq);
		else if (!h.pv.empty()) break;
	}
	if (h.pv.empty()) return std::nullopt;
	return h;
}

void apply_move_line(PosInfo &info, const Fields &f)
{
	const auto sqs = f.get("sq");
	if (!sqs) return;
	MoveEval *m = info.find(parse_square(*sqs));
	if (!m) return;
	const auto part = f.get("part");
	if (!part) {
		// an answer without the stage part (parts=count) has these rows without stage, missing and link:
		// they keep what an answer with the stage part said
		m->in_book = f.num("book").value_or(0) == 1;
		m->leaf = f.num("leaf").value_or(0) == 1;
		if (auto st = f.num("stage")) {
			m->book_row = true;
			m->stage = static_cast<int>(*st);
			m->missing = f.num("missing").value_or(-1);
			const auto l = f.num("link");
			m->has_link = l.has_value();
			m->link = static_cast<int>(l.value_or(0));
		}
		if (m->in_book) {
			m->book_value = static_cast<int>(f.num("value").value_or(0));
			m->book_level = static_cast<int>(f.num("level").value_or(0));
			m->lines = f.num("lines").value_or(-1);
		} else if (m->leaf) {
			m->leaf_value = static_cast<int>(f.num("value").value_or(0));
			m->leaf_level = static_cast<int>(f.num("level").value_or(0));
		}
	} else if (*part == "umi") {
		m->umi_known = true;
		const std::string_view u = f.get("umi").value_or("");
		const size_t c = u.find(':');
		if (u == "none" || c == std::string_view::npos) {
			m->umi_none = true;
		} else {
			std::from_chars(u.data(), u.data() + c, m->umi_black);
			std::from_chars(u.data() + c + 1, u.data() + u.size(), m->umi_white);
		}
		m->umi_exact = f.num("exact").value_or(1) != 0;
	} else if (*part == "count") {
		m->positions = f.num("positions").value_or(-1);
	}
}

bool shown_value(const MoveEval &m, bool use_book, int *value)
{
	if (use_book && m.in_book) {
		*value = m.book_value;
		return true;
	}
	if (m.searched) {
		*value = m.score;
		return true;
	}
	if (use_book && m.leaf) {
		*value = m.leaf_value;
		return true;
	}
	return false;
}

std::optional<int> shown_hundredths(const MoveEval &m, bool use_book)
{
	// (the order of shown_value: a value of the book goes before the search)
	return m.searched && !(use_book && m.in_book) ? m.score_100 : std::nullopt;
}

int shown_level(const MoveEval &m, bool use_book)
{
	if (m.searched) return m.depth;
	if (use_book && m.leaf) return m.leaf_level;
	return 0;
}

int echo_marker(std::string_view line)
{
	const size_t e = line.find("echo");
	if (e == std::string_view::npos) return -1;
	const size_t m = line.find("\"M", e);
	if (m == std::string_view::npos) return -1;
	int n = 0;
	size_t i = m + 2;
	if (i >= line.size() || line[i] < '0' || line[i] > '9') return -1;
	for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i) n = n * 10 + (line[i] - '0');
	if (i >= line.size() || line[i] != '"') return -1;
	return n;
}

namespace {

// whether the text begins an analysis line: "@<word> id=<number>" and a space or the end
bool analysis_head(std::string_view s)
{
	static constexpr std::string_view kWords[] = {"begin", "move", "level", "line", "end", "cancel", "error"};
	if (!s.starts_with('@')) return false;
	s.remove_prefix(1);
	for (const std::string_view w : kWords) {
		if (!s.starts_with(w) || !s.substr(w.size()).starts_with(" id=")) continue;
		std::string_view n = s.substr(w.size() + 4);
		if (n.starts_with('-')) n.remove_prefix(1);
		size_t k = 0;
		while (k < n.size() && n[k] >= '0' && n[k] <= '9') ++k;
		return k > 0 && (k == n.size() || n[k] == ' ');
	}
	return false;
}

// whether the rest of a line from an '@' is an analysis line: its head, then only words "key=value" (no '"': an
// analysis line quoted in another line, as in a warning, is not one)
bool analysis_rest(std::string_view s)
{
	if (!analysis_head(s)) return false;
	for (size_t i = s.find(' '); i != std::string_view::npos;) {
		const size_t e = s.find(' ', i + 1);
		const std::string_view word = s.substr(i + 1, e == std::string_view::npos ? std::string_view::npos : e - i - 1);
		if (!word.empty() && (word.find('=') == std::string_view::npos || word.find('"') != std::string_view::npos))
			return false;
		i = e;
	}
	return true;
}

}  // namespace

void unmix_lines(std::vector<std::string> &lines, std::string &open)
{
	std::vector<std::string> out;
	out.reserve(lines.size() + 1);
	for (std::string &line : lines) {
		if (analysis_head(line)) {
			out.push_back(std::move(line));
			continue;
		}
		size_t at = std::string::npos;
		for (size_t k = line.find('@', 1); k != std::string::npos; k = line.find('@', k + 1))
			if (analysis_rest(std::string_view(line).substr(k))) {
				at = k;
				break;
			}
		if (at != std::string::npos) {
			open.append(line, 0, at);
			out.push_back(line.substr(at));
			continue;
		}
		if (!open.empty()) {
			line.insert(0, open);
			open.clear();
		}
		out.push_back(std::move(line));
	}
	lines = std::move(out);
}

bool move_exact(const MoveEval &m, const Position &p)
{
	return m.searched && m.bound == 0 && m.selectivity >= 100 && m.depth >= p.empties() - 1;
}

char shown_bound(const MoveEval &m, bool use_book)
{
	// (the order of shown_value: a value of the book goes before the search, a leaf after it)
	if (use_book && m.in_book) return 0;
	return m.searched ? m.bound : 0;
}

std::vector<LineEval> backward_line(const Game &g, const AnalysisCache &cache, bool use_book, bool backward)
{
	const int n = g.size();
	std::vector<LineEval> line(n + 1);
	for (int i = n; i >= 0; --i) {
		const Position &p = g.at(i);
		LineEval &e = line[i];
		const LineEval *next = i < n ? &line[i + 1] : nullptr;
		const bool turn = i < n && g.at(i + 1).side != p.side;  // the side changes to the next position
		auto from_next = [&](int v) { return turn ? -v : v; };
		auto from_next_100 = [&](std::optional<int> v) { return v ? std::optional<int>(from_next(*v)) : v; };
		if (p.game_over()) {
			const int b = std::popcount(p.black), w = std::popcount(p.white), em = 64 - b - w;
			const int diff = b > w ? b - w + em : b < w ? b - w - em : 0;
			e.known = e.complete = e.exact = true;
			e.best = p.side == kBlack ? diff : -diff;
			e.lower = e.upper = e.best;
			continue;
		}
		if (p.must_pass()) {
			if (next && next->known) {
				e.known = e.played_known = true;
				e.complete = next->complete;
				e.best = e.played = from_next(next->best);
				e.best_100 = e.played_100 = from_next_100(next->best_100);
				e.lower = turn ? -next->upper : next->lower;
				e.upper = turn ? -next->lower : next->upper;
				e.exact = e.played_exact = next->exact;
				e.bound = e.played_bound = turn ? other_side_bound(next->bound) : next->bound;
			}
			continue;
		}
		const PosInfo *info = cache.peek(p);
		if (!info) continue;
		constexpr int unbounded = LineEval::unbounded;
		int lower = -unbounded, upper = -unbounded;
		std::optional<int> lower_100;  // the decimals of the best value
		bool all = !info->moves.empty(), lower_exact = false, omitted = false;
		const bool complete_book = use_book && info->in_book && !info->book_preview_id && (info->values_done || info->book_peeked);
		for (const MoveEval &m : info->moves) {
			int v = 0;
			bool known = shown_value(m, use_book, &v);
			std::optional<int> v_100 = shown_hundredths(m, use_book);
			bool ex = known && !(use_book && m.in_book) && move_exact(m, p);
			char bound = known ? shown_bound(m, use_book) : 0;
			bool improved = false;
			const bool played = i < n && m.sq == g.moves()[i];
			if (played && backward && next && next->complete && !(use_book && m.in_book) && !ex) {
				v = from_next(next->best);
				v_100 = from_next_100(next->best_100);
				ex = next->exact;
				bound = turn ? other_side_bound(next->bound) : next->bound;
				known = improved = true;
			}
			if (played) {
				e.played_known = known;
				e.played = v;
				e.played_100 = v_100;
				e.played_exact = ex;
				e.played_bound = bound;
				e.played_improved = improved;
			}
			if (!known) {
				// A completed book value covers the other non-book moves through its best leaf.
				if (complete_book) omitted = true;
				else all = false;
				continue;
			}
			const int lo = improved ? (turn ? -next->upper : next->lower) : (bound == '<' ? -unbounded : v);
			const int hi = improved ? (turn ? -next->lower : next->upper) : (bound == '>' ? unbounded : v);
			if (lo > lower) lower_100 = v_100;
			else if (lo == lower && v_100) lower_100 = std::max(lower_100.value_or(*v_100), *v_100);
			if (lo > lower || (lo == lower && ex)) {
				lower = lo;
				lower_exact = ex;
			}
			upper = std::max(upper, hi);
		}
		e.lower = lower;
		e.upper = all ? upper : unbounded;
		if (lower != -unbounded || (all && upper != -unbounded && upper != unbounded)) {
			e.known = true;
			if (lower == e.upper) {
				e.best = lower;
				e.best_100 = lower_100;
				e.exact = all && lower_exact && !omitted;
			} else if (lower != -unbounded) {
				e.best = lower;
				e.best_100 = lower_100;
				e.bound = '>';
			} else {
				e.best = upper;
				e.bound = '<';
			}
		}
		e.complete = all;
	}
	return line;
}

std::optional<MissingLine> parse_missing_line(const Fields &f)
{
	if (f.kind() != "line") return std::nullopt;
	MissingLine ml;
	const std::string_view mv = f.get("moves").value_or("");
	if (mv.size() % 2) return std::nullopt;
	for (size_t k = 0; k < mv.size(); k += 2) {
		const int sq = parse_square(mv.substr(k, 2));
		if (sq == kNoMove) return std::nullopt;
		ml.moves.push_back(sq);
	}
	ml.leaf = parse_square(f.get("leaf").value_or(""));
	ml.value = static_cast<int>(f.num("value").value_or(0));
	ml.empties = static_cast<int>(f.num("empties").value_or(0));
	if (ml.moves.empty()) return std::nullopt;
	return ml;
}

std::vector<EndRange> end_ranges(int level)
{
	// each row: the largest number of empty squares read at 73, 87, 95, 98, 99 and 100 % (0: not read at it)
	struct Row {
		int lo, hi;
		int at[6];
	};
	static constexpr int kPercent[6] = {73, 87, 95, 98, 99, 100};
	static constexpr Row kRows[] = {
		{11, 12, {0, 0, 0, 24, 0, 21}},  {13, 18, {0, 27, 0, 24, 0, 21}},  {19, 21, {0, 30, 0, 27, 0, 24}},
		{22, 24, {33, 0, 30, 0, 27, 24}}, {25, 27, {0, 33, 0, 30, 0, 27}},  {28, 29, {36, 0, 33, 0, 30, 27}},
		{30, 31, {0, 36, 0, 33, 0, 30}},  {32, 33, {39, 0, 36, 0, 33, 30}}, {34, 35, {0, 39, 0, 36, 33, 30}},
	};
	int at[6] = {};
	if (level <= 0) return {};
	if (level <= 10) {
		at[5] = 2 * level;
	} else if (level >= 60) {
		at[5] = 60;
	} else if (level >= 36) {
		for (int i = 0; i < 6; ++i) at[i] = level + 9 - 3 * i;
	} else {
		for (const Row &r : kRows)
			if (r.lo <= level && level <= r.hi) std::copy(std::begin(r.at), std::end(r.at), at);
	}
	std::vector<EndRange> out;
	// from the most empty squares: a range keeps only the part on the board (at most 60 empty squares)
	for (int i = 0; i < 6; ++i) {
		if (at[i] == 0) continue;
		const int next = [&] {
			for (int j = i + 1; j < 6; ++j)
				if (at[j]) return at[j];
			return 0;
		}();
		if (next >= 60) continue;
		out.push_back({std::min(at[i], 60), kPercent[i]});
	}
	return out;
}

}  // namespace ng
