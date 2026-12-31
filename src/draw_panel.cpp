// The information bar, the right panel (tabs, range row, the table of moves, the book and record tabs, the
// graph of values) and the log row.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <optional>
#include <set>
#include <span>
#include <utility>

#include "app.h"
#include "lang.h"
#include "measure.h"
#include "paths.h"

namespace ng {

namespace {

// "x/y" of stage k (3..), from the ranges asked
std::wstring stage_range(const App &app, int k)
{
	std::vector<std::string> parts;
	size_t i = 0;
	while (i <= app.stages_.size()) {
		size_t e = app.stages_.find(',', i);
		if (e == std::string::npos) e = app.stages_.size();
		parts.push_back(app.stages_.substr(i, e - i));
		i = e + 1;
	}
	const size_t idx = static_cast<size_t>(k - 3);
	return idx < parts.size() ? widen(parts[idx]) : L"?";
}

std::wstring stage_meaning(const App &app, int k)
{
	if (k <= 2) return lang::t("stage." + std::to_string(k));
	std::wstring r = stage_range(app, k);
	for (auto &c : r)
		if (c == L'/') c = L' ';
	return lang::f("stage.n", {std::to_wstring(k), widen(app.base_), r});
}

void stage_dot(Gfx &gx, const Theme &th, int k, PointF p, float r)
{
	auto *dc = gx.dc();
	const StageStyle &st = th.stage[std::clamp(k, 0, 7)];
	const GradientStop stops[3] = {{0, st.top}, {0.5f, st.mid}, {1, st.bottom}};
	if (auto *g = k >= 3 ? gx.gradient(300 + k, stops, 3) : nullptr) {
		g->SetStartPoint({p.x, p.y - r});
		g->SetEndPoint({p.x, p.y + r});
		dc->fill_ellipse(ellipse(p, r, r), g);
	} else {  // (also when the gradient could not be made)
		dc->fill_ellipse(ellipse(p, r, r), gx.brush(st.mid));
	}
	dc->draw_ellipse(ellipse(p, r, r), gx.brush(k == 7 ? rgb(0xffffff) : rgb(0x09090b, 0.8f)), 1.0f);
}

// a value with its sign: +3, 0, -2
std::wstring signed_value(int v) { return (v > 0 ? L"+" : L"") + std::to_wstring(v); }
// with its two decimals when there are some to show
std::wstring signed_value(int v, std::optional<int> v_100) { return v_100 ? (*v_100 > 0 ? L"+" : L"") + hundredths_text(*v_100) : signed_value(v); }

// the umigame numbers of a move (black:white), "≦" before them while they are not exact
std::wstring umi_text(const MoveEval &m)
{
	std::wstring s = m.umi_none ? lang::t("table.umi_none") : std::to_wstring(m.umi_black) + L":" + std::to_wstring(m.umi_white);
	if (!m.umi_exact) s = L"≦" + s;
	return s;
}

// the best value of the position after i moves, from black
std::optional<int> black_value(const App &app, int i, const std::vector<LineEval> &line, char &bound)
{
	const Position &p = app.game_.at(i);
	const auto &e = line[i];
	if (!e.known) return std::nullopt;
	bound = p.side == kBlack ? e.bound : other_side_bound(e.bound);
	return p.side == kBlack ? e.best : -e.best;
}

// the stage of the i-th move (the move from the position after i moves), -1 unknown
int move_stage(const App &app, int i)
{
	if (i < 0 || i >= app.game_.size()) return -1;
	const PosInfo *info = std::as_const(app.cache_).peek(app.game_.at(i));
	if (!info) return -1;
	const MoveEval *m = info->find(app.game_.moves()[i]);
	if (!m || !m->book_row) return -1;
	return m->stage;
}

void rounded(Gfx &gx, const RectF &r, float rad, const Color &fill)
{
	gx.dc()->fill_rounded(round_rect(r, rad, rad), gx.brush(fill));
}

// the background of a row of a table or a list: the row chosen, else the row under the mouse
void row_back(App &app, const Theme &th, const RectF &r, bool chosen, bool hover)
{
	if (chosen) rounded(app.gfx_, r, 4 * app.lay_.scale, with_alpha(th.accent, 0.25f));
	else if (hover) rounded(app.gfx_, r, 4 * app.lay_.scale, with_alpha(th.text, 0.07f));
}

void draw_tabs(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	const Layout &L = app.lay_;
	TextFormat *f = gx.text(L.font, false, Align::Center);
	const char *keys[] = {"tab.moves", "tab.book", "tab.record", "tab.list", "tab.tree"};
	constexpr int n = static_cast<int>(Tab::Count);
	app.tab_rects_.clear();
	float x = L.tabs.left;
	const float h = L.tabs.bottom - L.tabs.top;
	// a narrow panel: the padding gets smaller first, then the letters
	const float gap = 4 * L.scale, room = L.tabs.right - L.tabs.left;
	float tw[n];
	auto measure = [&](TextFormat *ff) {
		float sum = 0;
		for (int i = 0; i < n; ++i) sum += tw[i] = gx.text_width(lang::t(keys[i]), ff);
		return sum;
	};
	float sum = measure(f);
	float pad = L.font * 1.6f;
	if (sum + n * pad + (n - 1) * gap > room) {
		pad = std::max(L.font * 0.5f, (room - sum - (n - 1) * gap) / n);
		if (sum + n * pad + (n - 1) * gap > room) {
			f = gx.text(L.font_s, false, Align::Center);
			sum = measure(f);
			pad = std::max(L.font_s * 0.4f, (room - sum - (n - 1) * gap) / n);
		}
	}
	for (int i = 0; i < n; ++i) {
		const std::wstring &s = lang::t(keys[i]);
		const float w = tw[i] + pad;
		const RectF r{x, L.tabs.top, x + w, L.tabs.bottom};
		const bool on = static_cast<int>(app.tab_) == i;
		rounded(gx, r, h * th.tab_round, on ? th.accent : th.panel2);
		gx.draw_text(s, f, r, on ? th.accent_text : th.text);
		app.tab_rects_.emplace_back(i, r);
		x += w + 4 * L.scale;
	}
}

void draw_field(App &app, const Theme &th, int which, const Layout::Field &fd, int value, int hi)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const float h = fd.box.bottom - fd.box.top;
	const bool editing = app.edit_field_ == which;
	rounded(gx, fd.box, h * th.tab_round * 0.6f, th.panel2);
	dc->draw_rounded(round_rect(fd.box, h * th.tab_round * 0.6f, h * th.tab_round * 0.6f),
	                         gx.brush(editing ? th.accent : th.line), editing ? 2.0f * L.scale : 1.0f);
	TextFormat *f = gx.text(L.font, false, Align::Center, Face::Number);
	gx.draw_text(editing ? app.edit_text_ + L"|" : std::to_wstring(value), f, fd.box, th.text);
	if (fd.track.right - fd.track.left < 4) return;
	const float cy = (fd.track.top + fd.track.bottom) / 2;
	const float th_h = std::max(3.0f, 4 * L.scale);
	rounded(gx, rect_f(fd.track.left, cy - th_h / 2, fd.track.right, cy + th_h / 2), th_h / 2, th.line);
	const float x = fd.track.left + (fd.track.right - fd.track.left) * value / static_cast<float>(hi);
	rounded(gx, rect_f(fd.track.left, cy - th_h / 2, x, cy + th_h / 2), th_h / 2, th.accent);
	const float r = std::round(7 * L.scale);
	dc->fill_ellipse(ellipse({x, cy}, r, r), gx.brush(th.accent));
	dc->draw_ellipse(ellipse({x, cy}, r, r), gx.brush(th.panel), 2.0f * L.scale);
}

void draw_range(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	const Layout &L = app.lay_;
	TextFormat *f = gx.text(L.font, false);
	gx.draw_text(lang::t("range.title"), f, rect_f(L.range.left, L.range.top, L.fx.box.left, L.range.bottom), th.text_dim);
	const float gap = std::round(8 * L.scale);
	const float lx = gx.text_width(lang::t("range.x"), f), ly = gx.text_width(lang::t("range.y"), f);
	gx.draw_text(lang::t("range.x"), f, rect_f(L.fx.box.left - lx - gap * 0.5f, L.range.top, L.fx.box.left, L.range.bottom), th.text);
	gx.draw_text(lang::t("range.y"), f, rect_f(L.fy.box.left - ly - gap * 0.5f, L.range.top, L.fy.box.left, L.range.bottom), th.text);
	draw_field(app, th, 1, L.fx, app.loss_x_, 64);
	draw_field(app, th, 2, L.fy, app.loss_y_, 128);
}

void draw_moves_table(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF T = L.table;
	const float em = L.font;
	struct Col {
		Column c;
		const char *key;
		float w;
	};
	std::vector<Col> cols = {{Column::Move, "col.move", 2.4f * em},       {Column::Value, "col.value", 3.6f * em},
	                         {Column::Stage, "col.stage", 6.4f * em},     {Column::Umi, "col.umi", 5.4f * em},
	                         {Column::Missing, "col.missing", 4.4f * em}, {Column::Positions, "col.positions", 6.6f * em},
	                         {Column::Level, "col.level", 2.6f * em}};
	if (app.umi_ == UmiMode::Off) std::erase_if(cols, [](const Col &c) { return c.c == Column::Umi; });
	if (app.compare_) cols.insert(cols.begin() + 2, Col{Column::Compare, "col.compare", 4.4f * em});
	const float W = T.right - T.left;
	auto total = [&] {
		float s = 0;
		for (auto &c : cols) s += c.w;
		return s;
	};
	// narrow: leave out the columns of less use first
	for (Column drop : {Column::Level, Column::Positions, Column::Missing, Column::Umi}) {
		if (total() <= W) break;
		std::erase_if(cols, [&](const Col &c) { return c.c == drop; });
	}
	const float extra = std::max(0.0f, (W - total()) / cols.size());
	app.col_rects_.clear();
	float x = T.left;
	const float rh = std::round(L.row * 0.92f);
	rounded(gx, rect_f(T.left, T.top, T.right, T.top + rh), 4 * L.scale, th.panel2);
	TextFormat *hf = gx.text(L.font_s, true, Align::Center);
	for (auto &c : cols) {
		const RectF r{x, T.top, x + c.w + extra, T.top + rh};
		std::wstring s = c.c == Column::Compare ? lang::t(app.other_kind() == EngineKind::Newedax ? "engine.newedax" : "engine.nikque")
		                                        : lang::t(c.key);
		if (app.sort_col_ == c.c) s += app.sort_desc_ ? L" ▼" : L" ▲";
		gx.draw_text(s, hf, r, th.text_dim);
		app.col_rects_.emplace_back(c.c, r);
		x = r.right;
	}

	app.row_rects_.clear();
	const Position &p = app.game_.now();
	const PosInfo *info = std::as_const(app.cache_).peek(p);
	if (!info || info->moves.empty()) {
		TextFormat *f = gx.text(L.font, false, Align::Center);
		gx.draw_text(p.game_over() ? lang::t("table.game_over") : lang::t("table.wait"), f,
		             rect_f(T.left, T.top + rh, T.right, T.top + rh * 3), th.text_dim);
		return;
	}
	const std::vector<const MoveEval *> rows = app.sorted_moves(*info);
	const int fit = std::max(1, static_cast<int>((T.bottom - T.top - rh) / rh));
	app.table_scroll_ = std::clamp(app.table_scroll_, 0, std::max(0, static_cast<int>(rows.size()) - fit));
	TextFormat *f = gx.text(L.font, false, Align::Center, Face::Number);
	TextFormat *fs = gx.text(L.font_s, false, Align::Center);
	// a value still to come: not after a hint that ended without the move, nor after a book analysis that ended with an
	// error (as the board: App::cell_view)
	const bool search_waits = app.eng_[1].alive && !(info->search_done && info->search_level == app.level_);
	const bool book_waits = app.use_book_ && app.eng_[0].alive && !info->book_done && !info->book_failed;
	float y = T.top + rh;
	dc->push_clip(rect_f(T.left, T.top + rh, T.right, T.bottom));
	for (int i = app.table_scroll_; i < static_cast<int>(rows.size()) && y < T.bottom; ++i, y += rh) {
		const MoveEval &m = *rows[i];
		const RectF row{T.left, y, T.right, y + rh};
		app.row_rects_.emplace_back(m.sq, row);
		row_back(app, th, row, m.sq == app.selected_sq_, m.sq == app.hover_sq_);
		int v = 0;
		bool hv = shown_value(m, app.use_book_, &v);
		std::optional<int> v_100 = shown_hundredths(m, app.use_book_);
		// the move played next in the game: the value that came back from the next position
		const int cur = app.game_.cursor();
		const bool improved = app.line_.size() == static_cast<size_t>(app.game_.size()) + 1 && cur < app.game_.size() &&
		                      app.game_.moves()[cur] == m.sq && app.line_[cur].played_improved;
		if (improved) {
			v = app.line_[cur].played;
			v_100 = app.line_[cur].played_100;
			hv = true;
		}
		const int stage = (app.use_book_ && m.book_row) ? m.stage : -1;
		for (auto &[c, hr] : app.col_rects_) {
			const RectF r{hr.left, y, hr.right, y + rh};
			switch (c) {
			case Column::Move:
				gx.draw_text(widen(square_name(m.sq)), f, r, th.text);
				break;
			case Column::Value:
				if (hv) {
					std::wstring s = signed_value(v, app.decimals_ ? v_100 : std::nullopt);
					// the bound of the value shown ('<', '>'): of the value that came back when it did
					const char bound = improved ? app.line_[cur].played_bound : shown_bound(m, app.use_book_);
					if (bound) s.insert(s.begin(), static_cast<wchar_t>(bound));
					gx.draw_text(s, f, r, th.text);
				} else if (search_waits || book_waits) {
					gx.draw_text(L"…", f, r, th.text_dim);
				}
				break;
			case Column::Compare:
				if (m.cmp_searched) {
					std::wstring s = signed_value(m.cmp_score, app.decimals_ ? m.cmp_score_100 : std::nullopt);
					if (m.cmp_bound) s.insert(s.begin(), static_cast<wchar_t>(m.cmp_bound));
					gx.draw_text(s, f, r, th.text);
				} else if (app.cmp_busy_) {
					gx.draw_text(L"…", f, r, th.text_dim);
				}
				break;
			case Column::Stage:
				if (stage >= 0) {
					const float rr = std::round(L.font_s * 0.42f);
					stage_dot(gx, th, stage, {r.left + rr + 6 * L.scale, (r.top + r.bottom) / 2}, rr);
					std::wstring s = std::to_wstring(stage);
					if (stage >= 3) s += L" " + lang::f("table.done", {stage_range(app, stage)});
					if (m.has_link) s += L" ※";
					gx.draw_text(s, fs, rect_f(r.left + 2 * rr + 8 * L.scale, r.top, r.right, r.bottom), th.text);
				} else if (!app.precision_ && app.use_book_ && m.in_book) {
					gx.draw_text(L"\x2014", f, r, th.text_dim);  // (not computed: the setting)
				} else if (book_waits) {
					gx.draw_text(L"…", f, r, th.text_dim);
				}
				break;
			case Column::Missing:
				if (stage >= 1 && m.missing >= 0) gx.draw_text(lang::number(m.missing), f, r, th.text);
				break;
			case Column::Positions:
				if (m.positions >= 0) gx.draw_text(lang::number(m.positions), f, r, th.text);
				else if (m.lines >= 0) gx.draw_text(L"≈" + lang::number(m.lines), f, r, th.text_dim);
				break;
			case Column::Level: {
				const int lv = (app.use_book_ && m.in_book) ? m.book_level : shown_level(m, app.use_book_);
				const bool exact = !(app.use_book_ && m.in_book) && move_exact(m, p);
				std::wstring s = exact ? lang::t("cell.exact") : lv > 0 ? std::to_wstring(lv) : std::wstring();
				if (improved) s += L"\x2605";
				if (!s.empty()) gx.draw_text(s, gx.text(L.font, exact || improved, Align::Center), r, th.text);
				break;
			}
			case Column::Umi:
				if (m.umi_known) gx.draw_text(umi_text(m), f, r, th.text);
				break;
			default:
				break;
			}
		}
	}
	dc->pop_clip();
}

void draw_book_tab(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF T = L.table;
	TextFormat *f = gx.text(L.font, false);
	TextFormat *fm = gx.text(L.font, false, Align::Leading, Face::Number);
	const PosInfo *info = std::as_const(app.cache_).peek(app.game_.now());
	float y = T.top;
	const float rh = L.row;
	app.missing_rects_.clear();
	auto line = [&](const std::wstring &s, const Color &c) {
		gx.draw_text(s, f, rect_f(T.left + 4, y, T.right, y + rh), c);
		y += rh;
	};
	line(lang::f("book.engine", {app.engine_name()}), th.text_dim);
	if (!app.use_book_) {
		line(lang::t("book.off"), th.text);
		return;
	}
	if (!info || !info->book_begun) {
		line(lang::t("book.wait"), th.text_dim);
		return;
	}
	line(lang::t(info->in_book ? "book.in" : "book.out"), th.text);
	// the level counts in one line
	if (!info->levels_done) {
		line(lang::t("book.levels") + L"：" + lang::t("book.counting"), th.text_dim);
	} else {
		std::wstring s = lang::t("book.levels") + L"：";
		for (const auto &[lv, n] : info->levels) s += L" Lv" + std::to_wstring(lv) + L" " + lang::number(n);
		s += L"（" + lang::t("book.total") + L" " + lang::number(info->levels_positions) + L"）";
		line(s, th.text);
	}
	// the lines of best moves (both sides) and their ends not solved yet
	if (!info->best_done) {
		line(lang::t("best.head") + L"：" + lang::t("book.counting"), th.text_dim);
	} else if (info->best_error) {
		line(lang::t("best.head") + L"：" + lang::t("best.too_many"), th.text_dim);
	} else {
		line(lang::f("best.count", {lang::number(info->best_lines), lang::number(info->best_ends), lang::number(info->best_incomplete),
		                            lang::number(info->best_incomplete_ends)}),
		     th.text);
	}
	y += rh * 0.3f;

	// the leaves missing for the next stage of a move
	const MissingList &ms = app.missing_;
	if (!ms.asked || ms.sq == kNoMove || !(ms.pos == key_of(app.game_.now()))) {
		line(lang::t("book.missing.choose"), th.text_dim);
		return;
	}
	std::wstring head = lang::f("book.missing.head", {widen(square_name(ms.sq))});
	if (ms.done) head += L"  " + lang::f("book.missing.count", {std::to_wstring(ms.count)});
	else head += L"  " + lang::t("book.counting");
	line(head, th.text);
	if (ms.done && ms.lines.empty()) {
		line(lang::t("book.missing.none"), th.text_dim);
		return;
	}
	const int fit = std::max(1, static_cast<int>((T.bottom - y) / rh));
	app.missing_scroll_ = std::clamp(app.missing_scroll_, 0, std::max(0, static_cast<int>(ms.lines.size()) - fit));
	dc->push_clip(rect_f(T.left, y, T.right, T.bottom));
	for (int i = app.missing_scroll_; i < static_cast<int>(ms.lines.size()) && y < T.bottom; ++i, y += rh) {
		const MissingLine &ml = ms.lines[i];
		const RectF r{T.left, y, T.right, y + rh};
		row_back(app, th, r, false, inside(r, app.mouse_));
		std::wstring s = std::to_wstring(i + 1) + L". ";
		for (int mv : ml.moves) s += widen(square_name(mv)) + L" ";
		s += L"→ " + widen(square_name(ml.leaf)) + L"  ";
		s += lang::f("book.missing.detail", {std::to_wstring(ml.value), std::to_wstring(ml.empties)});
		gx.draw_text(s, fm, rect_f(r.left + 8 * L.scale, r.top, r.right, r.bottom), th.text);
		app.missing_rects_.emplace_back(i, r);
	}
	dc->pop_clip();
}

void draw_record_tab(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	const Layout &L = app.lay_;
	const RectF T = L.table;
	TextFormat *fn = gx.text(L.font_s, false, Align::Trailing, Face::Number);
	TextFormat *fm = gx.text(L.font, false, Align::Leading, Face::Number);
	app.record_rects_.clear();
	const float cw = std::round(L.font * 4.2f), rh = L.row;
	const int per_row = std::max(1, static_cast<int>((T.right - T.left) / cw));
	// the rows from the one the wheel has scrolled to (the last row is not scrolled above the bottom)
	const int rows = (app.game_.size() + per_row - 1) / per_row;
	const int fit = std::max(1, static_cast<int>((T.bottom - T.top) / rh));
	app.table_scroll_ = std::clamp(app.table_scroll_, 0, std::max(0, rows - fit));
	int shown = 0;
	for (int i = app.table_scroll_ * per_row; i < app.game_.size(); ++i) {
		const int mv = app.game_.moves()[i];
		const int col = shown % per_row, row = shown / per_row;
		const RectF r{T.left + col * cw, T.top + row * rh, T.left + (col + 1) * cw, T.top + (row + 1) * rh};
		if (r.bottom > T.bottom) break;
		++shown;
		const bool here = i + 1 == app.game_.cursor() || (mv == kPass && i + 2 == app.game_.cursor());
		if (here) rounded(gx, r, 4 * L.scale, with_alpha(th.accent, 0.3f));
		const bool after = i >= app.game_.cursor();
		gx.draw_text(std::to_wstring(i + 1), fn, rect_f(r.left, r.top, r.left + cw * 0.38f, r.bottom), th.text_dim);
		gx.draw_text(mv == kPass ? lang::t("record.pass") : widen(square_name(mv)), fm,
		             rect_f(r.left + cw * 0.45f, r.top, r.right, r.bottom), after ? th.text_dim : th.text);
		app.record_rects_.emplace_back(i + 1, r);
	}
	if (app.game_.size() == 0)
		gx.draw_text(lang::t("record.empty"), gx.text(L.font, false), rect_f(T.left + 4, T.top, T.right, T.top + rh), th.text_dim);
}

// the moves of a game as text, cut to the first n
std::wstring moves_text(std::span<const std::uint8_t> mv, size_t n)
{
	std::wstring s;
	for (size_t k = 0; k < mv.size() && k < n; ++k) s += widen(square_name(mv[k]));
	if (mv.size() > n) s += L"…";
	return s;
}

void draw_list_tab(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF T = L.table;
	TextFormat *f = gx.text(L.font, false);
	TextFormat *fm = gx.text(L.font, false, Align::Leading, Face::Number);
	const float rh = L.row;
	float y = T.top;
	app.list_rects_.clear();
	auto line = [&](const std::wstring &s, const Color &c) {
		gx.draw_text(s, f, rect_f(T.left + 4, y, T.right, y + rh), c);
		y += rh;
	};
	if (app.task_busy_) line(lang::f("task.running", {app.task_label_}), th.text_dim);
	if (app.list_.empty()) {
		if (!app.task_busy_) line(lang::t("list.empty"), th.text_dim);
		return;
	}
	std::wstring head = lang::f("list.head", {lang::number(static_cast<long long>(app.list_.size()))});
	if (!app.list_file_.empty()) head += L"  " + file_name(app.list_file_);
	if (app.list_index_ >= 0) head += L"  " + lang::f("list.at", {std::to_wstring(app.list_index_ + 1), lang::number(static_cast<long long>(app.list_.size()))});
	line(head, th.text);
	const bool hits = app.hits_shown_;
	if (hits) line(lang::f("list.hits", {lang::number(static_cast<long long>(app.hits_.size()))}), th.text);
	const int count = hits ? static_cast<int>(app.hits_.size()) : static_cast<int>(app.list_.size());
	const int fit = std::max(1, static_cast<int>((T.bottom - y) / rh));
	app.list_scroll_ = std::clamp(app.list_scroll_, 0, std::max(0, count - fit));
	// the game on the board is shown when the list opens on it
	dc->push_clip(rect_f(T.left, y, T.right, T.bottom));
	for (int k = app.list_scroll_; k < count && y < T.bottom; ++k, y += rh) {
		const int g = hits ? static_cast<int>(app.hits_[k].game) : k;
		const RectF r{T.left, y, T.right, y + rh};
		row_back(app, th, r, g == app.list_index_, inside(r, app.mouse_));
		const auto mv = app.list_.moves(static_cast<size_t>(g));
		std::wstring s = std::to_wstring(g + 1) + L". ";
		if (hits) s += lang::f("list.hit_ply", {std::to_wstring(app.hits_[k].ply)}) + L"  ";
		s += moves_text(mv, 24) + L"  (" + std::to_wstring(mv.size()) + L")";
		gx.draw_text(s, fm, rect_f(r.left + 8 * L.scale, r.top, r.right, r.bottom), th.text);
		app.list_rects_.emplace_back(k, r);
	}
	dc->pop_clip();
}

// a small picture of a position: the board, its lines and the discs
void draw_thumbnail(Gfx &gx, const Theme &th, const Position &p, const RectF &r, float scale)
{
	auto *dc = gx.dc();
	const float s = r.right - r.left, c = s / 8;
	dc->fill_rect(r, gx.brush(th.board));
	auto *grid = gx.brush(th.grid);
	for (int k = 1; k < 8; ++k) {
		dc->draw_line({r.left + k * c, r.top}, {r.left + k * c, r.bottom}, grid, std::max(1.0f, 0.5f * scale));
		dc->draw_line({r.left, r.top + k * c}, {r.right, r.top + k * c}, grid, std::max(1.0f, 0.5f * scale));
	}
	const float rr = c * 0.42f;
	for (int sq = 0; sq < 64; ++sq) {
		const bool black = (p.black >> sq) & 1, white = (p.white >> sq) & 1;
		if (!black && !white) continue;
		const EllipseF e = ellipse({r.left + (sq & 7) * c + c / 2, r.top + (sq >> 3) * c + c / 2}, rr, rr);
		dc->fill_ellipse(e, gx.brush(black ? th.black_stone : th.white_stone));
		dc->draw_ellipse(e, gx.brush(black ? th.black_rim : th.white_rim), black ? 0.6f * scale : std::max(0.6f * scale, th.white_rim_px * 0.5f * scale));
	}
}

// The bookmarks (kept lines), right above the graph: a small picture of the position of each, the oldest first. A
// click shows one, the right button opens its menu; the wheel slides the row.
void draw_bookmarks(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF B = L.bookmarks;
	app.kept_rects_.clear();
	if (!app.bookmarks_shown_ || B.bottom - B.top < 8) return;
	TextFormat *f = gx.text(L.font_s, false);
	const int count = static_cast<int>(app.kept_.size());
	if (count == 0) {
		gx.draw_text(lang::f("kept.empty", {app.keys_.describe(Action::Keep)}), f, rect_f(B.left + 4 * L.scale, B.top, B.right, B.bottom),
		             th.text_dim);
		return;
	}
	const float pad = std::round(3 * L.scale), gap = std::round(6 * L.scale);
	const float size = std::floor(B.bottom - B.top - 2 * pad);
	const int fit = std::max(1, static_cast<int>((B.right - B.left + gap) / (size + gap)));
	app.kept_scroll_ = std::clamp(app.kept_scroll_, 0, std::max(0, count - fit));
	TextFormat *fn = gx.text(std::round(L.font_s * 0.9f), true, Align::Center, Face::Number);
	dc->push_clip(B);
	float x = B.left + pad;
	for (int i = app.kept_scroll_; i < count && x < B.right; ++i, x += size + gap) {
		const App::Kept &e = app.kept_[static_cast<size_t>(i)];
		Game g;
		g.reset(e.start);
		for (const int m : e.moves)
			if (m != kPass) g.play(m);
		g.go_to(e.cursor);
		const RectF r{x, B.top + pad, x + size, B.top + pad + size};
		const Position &p = g.now();
		auto draw = [&] { draw_thumbnail(gx, th, p, r, L.scale); };
		// (only whole pictures inside the clip are kept: CopyFromBitmap reads outside the clip too)
		if (r.left >= B.left && r.top >= B.top && r.right <= B.right && r.bottom <= B.bottom)
			gx.draw_picture(std::to_wstring(p.black) + L"," + std::to_wstring(p.white) + L"," +
			                    std::to_wstring(static_cast<int>(app.design_)) + L"," + std::to_wstring(L.scale),
			                r, draw);
		else
			draw();
		// its number on a small label at the upper left
		const std::wstring num = std::to_wstring(i + 1);
		const float lw = std::max(size * 0.32f, gx.text_width(num, fn) + 6 * L.scale), lh = std::round(L.font_s * 1.15f);
		const RectF lr{r.left, r.top, r.left + lw, r.top + lh};
		rounded(gx, lr, 3 * L.scale, with_alpha(th.panel, 0.85f));
		gx.draw_text(num, fn, lr, th.text);
		const bool on = i == app.kept_sel_, hover = i == app.kept_hover_;
		if (on || hover) {
			const float w = (on ? 2.5f : 1.5f) * L.scale;
			dc->draw_rect(rect_f(r.left + w / 2, r.top + w / 2, r.right - w / 2, r.bottom - w / 2), gx.brush(on ? th.accent : th.text_dim), w);
		}
		app.kept_rects_.emplace_back(i, r);
	}
	dc->pop_clip();
	// more pictures than the row holds: small arrows at the ends
	if (app.kept_scroll_ > 0) gx.draw_text(L"\x2039", f, rect_f(B.left - 2, B.top, B.left + 10 * L.scale, B.bottom), th.text);
	if (app.kept_scroll_ + fit < count) gx.draw_text(L"\x203a", f, rect_f(B.right - 8 * L.scale, B.top, B.right + 2, B.bottom), th.text);
}

// the squares of the open nodes right below the node "path", a bit each (path is the same after)
std::uint64_t open_below(const std::set<std::vector<int>> &nodes, std::vector<int> &path)
{
	std::uint64_t bits = 0;
	const size_t n = path.size();
	path.push_back(0);
	auto below = [&](std::set<std::vector<int>>::const_iterator it) {
		return it != nodes.end() && it->size() > n && std::equal(path.begin(), path.begin() + n, it->begin());
	};
	for (auto it = nodes.lower_bound(path); below(it); it = nodes.lower_bound(path)) {
		const int sq = (*it)[n];
		if (it->size() == n + 1 && sq >= 0 && sq < 64) bits |= std::uint64_t{1} << sq;
		path[n] = sq + 1;  // past the nodes under this one
	}
	path.pop_back();
	return bits;
}

// The tree of the book lines from the root: the book moves of each open position (links, then the leaf, best
// first), the value from the side that plays the move, the stage, the umigame numbers and the level.
void draw_tree_tab(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF T = L.table;
	const float em = L.font;
	const float rh = std::round(L.row * 0.92f);
	app.tree_rows_.clear();
	TextFormat *f = gx.text(L.font, false);
	TextFormat *fn = gx.text(L.font, false, Align::Center, Face::Number);
	TextFormat *fm = gx.text(L.font, false, Align::Leading, Face::Number);
	TextFormat *fs = gx.text(L.font_s, false, Align::Center);
	TextFormat *hf = gx.text(L.font_s, true, Align::Center);
	TextFormat *hl = gx.text(L.font_s, true, Align::Leading);

	if (!app.use_book_ || !app.eng_[0].alive) {
		gx.draw_text(lang::t("tree.no_book"), f, rect_f(T.left + 4, T.top, T.right, T.top + rh), th.text_dim);
		return;
	}
	struct Col {
		Column c;
		const char *key;
		float w;
	};
	std::vector<Col> cols = {{Column::Value, "col.value", 3.6f * em}, {Column::Stage, "col.stage", 3.6f * em},
	                         {Column::Umi, "col.umi", 5.4f * em}, {Column::Level, "col.level", 2.6f * em}};
	if (app.umi_ == UmiMode::Off) std::erase_if(cols, [](const Col &c) { return c.c == Column::Umi; });
	auto total = [&] {
		float s = 0;
		for (auto &c : cols) s += c.w;
		return s;
	};
	for (Column drop : {Column::Level, Column::Umi})
		if (total() > (T.right - T.left) - 9 * em) std::erase_if(cols, [&](const Col &c) { return c.c == drop; });
	std::vector<std::pair<Column, RectF>> spans;
	float x = T.right - total();
	const float line_right = x;
	rounded(gx, rect_f(T.left, T.top, T.right, T.top + rh), 4 * L.scale, th.panel2);
	// the explanation is cut at the first column (a narrow panel)
	dc->push_clip(rect_f(T.left, T.top, line_right - 4 * L.scale, T.top + rh));
	gx.draw_text(lang::f("tree.head", {std::to_wstring(app.tree_base_.now().ply() + 1)}), hl,
	             rect_f(T.left + 8 * L.scale, T.top, line_right, T.top + rh), th.text_dim);
	dc->pop_clip();
	for (auto &c : cols) {
		const RectF r{x, T.top, x + c.w, T.top + rh};
		gx.draw_text(lang::t(c.key), hf, r, th.text_dim);
		spans.emplace_back(c.c, r);
		x = r.right;
	}

	// the lines of the tree, depth first; a line keeps the line of the move before it, not the moves from the root
	// (those are made for the rows seen only: a deep tree has many thousand lines). They are kept (App::tree_lines_)
	// and made again only when the root, the open nodes or the cache changed: a line points into the cache, which
	// changes its generation before anything in it may change
	using Line = App::TreeLine;
	std::vector<Line> &lines = app.tree_lines_;
	const AnalysisCache &cache = app.cache_;  // (the peek that cannot change it: it keeps its generation)
	constexpr size_t kMaxLines = 20000;
	auto value_of = [](const MoveEval &m) { return m.in_book ? m.book_value : m.leaf_value; };
	std::vector<int> path;             // the moves from the root to the position built
	std::vector<const MoveEval *> ms;  // the moves of the positions on the way from the root, a part for each
	auto build = [&](auto &&self, const Position &p, int parent, int depth) -> void {
		if (lines.size() >= kMaxLines || p.game_over()) return;
		const PosInfo *info = cache.peek(p);
		if (!info || !info->values_done) {
			lines.push_back({parent, depth, p.side, nullptr});
			return;
		}
		const size_t first = ms.size();
		for (const MoveEval &m : info->moves)
			if (m.sq != kPass && (m.in_book || m.leaf)) ms.push_back(&m);
		const size_t last = ms.size();
		// the links first, then the best value; equal ones in the order of the analysis
		std::sort(ms.begin() + first, ms.end(), [&](const MoveEval *a, const MoveEval *b) {
			if (a->in_book != b->in_book) return a->in_book;
			if (value_of(*a) != value_of(*b)) return value_of(*a) > value_of(*b);
			return a < b;
		});
		if (first == last && depth == 0) {
			Line l{parent, depth, p.side, nullptr};
			l.none = true;
			lines.push_back(l);
		}
		const std::uint64_t open_bits = open_below(app.tree_open_, path);
		for (size_t k = first; k < last && lines.size() < kMaxLines; ++k) {
			const MoveEval *m = ms[k];
			Line l{parent, depth, p.side, m};
			l.link = m->in_book;
			l.open = l.link && (open_bits >> m->sq & 1);
			lines.push_back(l);
			if (l.open) {
				Position q = p.play(m->sq);
				if (q.must_pass()) q = q.play(kPass);
				path.push_back(m->sq);
				self(self, q, static_cast<int>(lines.size()) - 1, depth + 1);
				path.pop_back();
			}
		}
		ms.resize(first);
	};
	// the moves from the root to the move of a line
	auto path_of = [&](int i) {
		std::vector<int> moves;
		for (; i >= 0; i = lines[i].parent) moves.push_back(lines[i].m->sq);
		std::reverse(moves.begin(), moves.end());
		return moves;
	};
#ifdef NG_MEASURE
	LARGE_INTEGER t_build;
	QueryPerformanceCounter(&t_build);
#endif
	const PosKey root = key_of(app.tree_base_.now());
	const bool same = app.tree_lines_root_ == root && app.tree_lines_generation_ == cache.generation() &&
	                  app.tree_lines_open_ == app.tree_open_;
	if (!same) {
		lines.clear();
		build(build, app.tree_base_.now(), -1, 0);
		app.tree_lines_root_ = root;
		app.tree_lines_open_ = app.tree_open_;
		app.tree_lines_generation_ = cache.generation();
	}
#ifdef NG_MEASURE
	measure::trace("TREE rows=" + std::to_string(lines.size()) + " open=" + std::to_string(app.tree_open_.size()) +
	               " build_ms=" + std::to_string(measure::ms_since(t_build)));
#endif

	// the position shown, as moves from the root
	std::vector<int> here;
	for (int i = static_cast<int>(app.tree_base_.moves().size()); i < app.game_.cursor(); ++i)
		if (app.game_.moves()[i] != kPass) here.push_back(app.game_.moves()[i]);

	const float top = T.top + rh;
	const int fit = std::max(1, static_cast<int>((T.bottom - top) / rh));
	app.tree_scroll_ = std::clamp(app.tree_scroll_, 0, std::max(0, static_cast<int>(lines.size()) - fit));
	dc->push_clip(rect_f(T.left, top, T.right, T.bottom));
	float y = top;
	const float indent = std::round(em * 1.1f);
	for (int i = app.tree_scroll_; i < static_cast<int>(lines.size()) && y < T.bottom; ++i, y += rh) {
		const Line &l = lines[i];
		const RectF row{T.left, y, T.right, y + rh};
		// deep lines: the indent stops where the move would no longer fit
		const float lx = std::min(T.left + 4 * L.scale + indent * l.depth, std::max(T.left, line_right - 7 * em));
		if (!l.m) {
			gx.draw_text(l.none ? lang::t("tree.not_in_book") : lang::t("tree.wait"), f,
			             rect_f(lx + indent, y, line_right, y + rh), th.text_dim);
			continue;
		}
		const MoveEval &m = *l.m;
		std::vector<int> moves = path_of(i);
		row_back(app, th, row, moves == here, inside(row, app.mouse_));
		const RectF arrow{lx, y, lx + indent, y + rh};
		if (l.link) gx.draw_text(l.open ? L"\x25BE" : L"\x25B8", fn, arrow, th.text_dim);
		// the disc of the side that plays the move
		const float r = std::round(em * 0.32f);
		const PointF c{arrow.right + r + 2 * L.scale, (y + y + rh) / 2};
		dc->fill_ellipse(ellipse(c, r, r), gx.brush(l.side == kBlack ? th.black_stone : th.white_stone));
		// a black disc has the rim of the dim text: it is seen on the dark panel of the standard design too
		dc->draw_ellipse(ellipse(c, r, r), gx.brush(l.side == kBlack ? th.text_dim : th.white_rim), 1.0f);
		const Color ink = l.link ? th.text : th.text_dim;
		std::wstring name = widen(square_name(m.sq));
		if (!l.link) name += L"  " + lang::t("tree.leaf");
		gx.draw_text(name, fm, rect_f(c.x + r + 6 * L.scale, y, line_right, y + rh), ink);
		const int stage = m.book_row ? m.stage : -1;
		for (auto &[col, hr] : spans) {
			const RectF cr{hr.left, y, hr.right, y + rh};
			switch (col) {
			case Column::Value: {
				const int v = value_of(m);
				gx.draw_text(signed_value(v), fn, cr, ink);
				break;
			}
			case Column::Stage:
				if (stage >= 0 && l.link) {
					const float rr = std::round(L.font_s * 0.42f);
					stage_dot(gx, th, stage, {cr.left + rr + 6 * L.scale, (cr.top + cr.bottom) / 2}, rr);
					gx.draw_text(std::to_wstring(stage), fs, rect_f(cr.left + 2 * rr + 8 * L.scale, cr.top, cr.right, cr.bottom), ink);
				}
				break;
			case Column::Umi:
				if (m.umi_known) gx.draw_text(umi_text(m), fn, cr, ink);
				break;
			case Column::Level: {
				const int lv = m.in_book ? m.book_level : m.leaf_level;
				if (lv > 0) gx.draw_text(std::to_wstring(lv), fn, cr, ink);
				break;
			}
			default:
				break;
			}
		}
		app.tree_rows_.push_back({std::move(moves), row, arrow, l.link});
	}
	dc->pop_clip();
	if (lines.size() >= kMaxLines)
		gx.draw_text(lang::f("tree.too_many", {std::to_wstring(kMaxLines)}), fs, rect_f(T.left, T.bottom - rh, T.right, T.bottom), th.text_dim);
}

// The row of the moves as text, right above the graph. On the screen the text box stands over the text drawn here,
// which is for the images of the window.
void draw_record_box(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	const Layout &L = app.lay_;
	if (L.record_text.right <= L.record_text.left) return;
	const float rad = 4 * L.scale, pad = std::round(6 * L.scale);
	rounded(gx, L.record_text, rad, th.panel2);
	const RectF in{L.record_text.left + pad, L.record_text.top, L.record_text.right - pad, L.record_text.bottom};
	TextFormat *f = gx.text(L.font_s, false);
	const std::wstring moves = app.record_text();
	if (moves.empty()) gx.draw_text(lang::t("record.hint"), f, in, th.text_dim);
	else if (gx.text_width(moves, f) <= in.right - in.left) gx.draw_text(moves, f, in, th.text);
	else gx.draw_text(moves, gx.text(L.font_s, false, Align::Trailing), in, th.text);  // the last moves
	TextFormat *fc = gx.text(L.font_s, false, Align::Center);
	auto button = [&](const RectF &r, const char *key, bool hover) {
		rounded(gx, r, rad, hover ? th.accent : th.panel2);
		gx.draw_text(lang::t(key), fc, r, hover ? th.accent_text : th.text);
	};
	button(L.record_copy, "record.copy", app.record_hover_ == 1);
	button(L.record_paste, "record.paste", app.record_hover_ == 2);
}

void draw_graph(App &app, const Theme &th)
{
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	const RectF G = L.graph;
	rounded(gx, G, 6 * L.scale, th.panel2);
	const float lm = std::round(L.font_s * 2.6f), bm = std::round(L.font_s * 1.6f), m = 6 * L.scale;
	const RectF P{G.left + lm, G.top + m, G.right - m, G.bottom - bm};
	app.graph_plot_ = P;
	if (P.right - P.left < 20 || P.bottom - P.top < 20) return;

	const int n = app.game_.size();
	std::vector<std::optional<int>> vals(n + 1);
	std::vector<char> bounds(n + 1);
	const auto raw = app.line_.size() == vals.size() ? std::vector<LineEval>{}
	                                               : backward_line(app.game_, app.cache_, app.use_book_, false);
	const auto &line = raw.empty() ? app.line_ : raw;
	int range = 8;
	for (int i = 0; i <= n; ++i) {
		vals[i] = black_value(app, i, line, bounds[i]);
		if (vals[i]) range = std::max(range, std::abs(*vals[i]));
	}
	range = std::min(64, (range + 7) / 8 * 8);
	auto X = [&](int i) { return P.left + (P.right - P.left) * app.game_.at(i).ply() / 60.0f; };
	auto Y = [&](int v) { return (P.top + P.bottom) / 2 - (P.bottom - P.top) / 2 * v / static_cast<float>(range); };

	// the ranges the level of the analysis reads to the end: a band each, darker for a surer reading
	const std::vector<EndRange> ends = app.graph_end_ ? end_ranges(app.level_) : std::vector<EndRange>{};
	auto end_x = [&](size_t i) {
		const int e = i < ends.size() ? ends[i].empties : 0;
		return P.left + (P.right - P.left) * (60 - e) / 60.0f;
	};
	auto end_strength = [&](size_t i) { return (ends[i].percent - 73) / 27.0f; };
	for (size_t i = 0; i < ends.size(); ++i) {
		auto *b = gx.brush(th.exact);
		b->SetOpacity(0.08f + 0.2f * end_strength(i));
		dc->fill_rect(rect_f(end_x(i), P.top, end_x(i + 1), P.bottom), b);
	}

	TextFormat *fl = gx.text(L.font_s, false, Align::Trailing, Face::Number);
	TextFormat *fc = gx.text(L.font_s, false, Align::Center, Face::Number);
	for (int v : {-range, -range / 2, 0, range / 2, range}) {
		dc->draw_line({P.left, Y(v)}, {P.right, Y(v)}, gx.brush(v == 0 ? th.text_dim : th.line), v == 0 ? 1.5f : 1.0f);
		gx.draw_text(signed_value(v), fl, rect_f(G.left, Y(v) - L.font_s, P.left - 4, Y(v) + L.font_s),
		             th.text_dim, false);
	}
	for (int k = 0; k <= 60; k += 10) {
		const float x = P.left + (P.right - P.left) * k / 60.0f;
		dc->draw_line({x, P.top}, {x, P.bottom}, gx.brush(th.line), 1.0f);
		gx.draw_text(std::to_wstring(k), fc, rect_f(x - 20, P.bottom, x + 20, G.bottom), th.text_dim, false);
	}
	// a line where each range starts, with its probability ("to the end" for 100 %): on the first of two rows with room
	TextFormat *fe = gx.text(L.font_s, false, Align::Leading);
	const float lh = std::round(L.font_s * 1.4f);
	float free_x[2] = {P.left, P.left};
	for (size_t i = 0; i < ends.size(); ++i) {
		const float x = end_x(i);
		auto *b = gx.brush(th.exact);
		b->SetOpacity(0.45f + 0.55f * end_strength(i));
		dc->draw_line({x, P.top}, {x, P.bottom}, b, (ends[i].percent == 100 ? 2.0f : 1.0f) * L.scale);
		const std::wstring s = ends[i].percent == 100 ? lang::t("graph.exact") : std::to_wstring(ends[i].percent) + L"%";
		const float tw = gx.text_width(s, fe);
		for (int row = 0; row < 2; ++row) {
			if (x + 3 < free_x[row] || x + 3 + tw > P.right || P.top + lh * (row + 1) > P.bottom) continue;
			const float y = P.top + lh * row;
			gx.draw_text(s, fe, rect_f(x + 3, y, x + 3 + tw + 2, y + lh), th.exact, false);
			free_x[row] = x + 3 + tw + 4;
			break;
		}
	}
	// the place shown
	const float cx = X(app.game_.cursor());
	dc->draw_line({cx, P.top}, {cx, P.bottom}, gx.brush(th.accent), 2.0f * L.scale);
	// the line and the points (colored by the stage of the move that led there)
	int prev = -1;
	for (int i = 0; i <= n; ++i) {
		if (!vals[i]) continue;
		if (prev >= 0) dc->draw_line({X(prev), Y(*vals[prev])}, {X(i), Y(*vals[i])}, gx.brush(th.text_dim), 1.5f * L.scale);
		prev = i;
	}
	const float r = std::max(2.5f, 3.2f * L.scale);
	for (int i = 0; i <= n; ++i) {
		if (!vals[i]) continue;
		const int k = move_stage(app, i - 1);
		if (bounds[i]) {
			const float x = X(i), y = Y(*vals[i]);
			const float dy = bounds[i] == '>' ? -r : r;
			auto *b = gx.brush(th.text);
			dc->draw_line({x - r, y}, {x, y + dy}, b, 1.5f * L.scale);
			dc->draw_line({x + r, y}, {x, y + dy}, b, 1.5f * L.scale);
		} else if (k < 0) {
			dc->fill_ellipse(ellipse({X(i), Y(*vals[i])}, r * 0.8f, r * 0.8f), gx.brush(th.text_dim));
		} else {
			stage_dot(gx, th, k, {X(i), Y(*vals[i])}, r);
		}
	}
}

}  // namespace

void draw_panel(App &app)
{
	if (app.panel_hidden_) return;
	const Theme &th = theme(app.design_);
	Gfx &gx = app.gfx_;
	const Layout &L = app.lay_;
	gx.dc()->fill_rect(L.panel, gx.brush(th.panel));
	draw_tabs(app, th);
	draw_range(app, th);
	switch (app.tab_) {
	case Tab::Moves: draw_moves_table(app, th); break;
	case Tab::Book: draw_book_tab(app, th); break;
	case Tab::List: draw_list_tab(app, th); break;
	case Tab::Tree: draw_tree_tab(app, th); break;
	default: draw_record_tab(app, th); break;
	}
	draw_bookmarks(app, th);
	const float cy = (L.splitter.top + L.splitter.bottom) / 2;
	gx.dc()->draw_line({L.splitter.left + 40 * L.scale, cy}, {L.splitter.right - 40 * L.scale, cy}, gx.brush(th.line),
	                  2.0f * L.scale);
	draw_record_box(app, th);
	draw_graph(app, th);
}

void draw_bar(App &app)
{
	const Theme &th = theme(app.design_);
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	dc->fill_rect(L.bar, gx.brush(th.panel));
	dc->draw_line({L.bar.left, L.bar.bottom - 0.5f}, {L.bar.right, L.bar.bottom - 0.5f}, gx.brush(th.line), 1.0f);
	TextFormat *f = gx.text(L.font, false);
	const Position &p = app.game_.now();
	const int b = std::popcount(p.black), w = std::popcount(p.white);
	std::vector<std::wstring> parts;
	if (app.editing_) {
		const Position &e = app.edit_pos_;
		parts.push_back(lang::f("bar.editing", {lang::t(e.side == kBlack ? "bar.black" : "bar.white"),
		                                        std::to_wstring(std::popcount(e.black)), std::to_wstring(std::popcount(e.white))}));
	} else if (p.game_over()) parts.push_back(lang::t("bar.game_over") + L"  " + lang::f("bar.discs", {std::to_wstring(b), std::to_wstring(w)}));
	else
		parts.push_back(lang::f("bar.ply", {std::to_wstring(p.ply() + 1)}) + L" " +
		                lang::t(p.side == kBlack ? "bar.black" : "bar.white") + L"  " +
		                lang::f("bar.discs", {std::to_wstring(b), std::to_wstring(w)}));
	std::wstring eng = app.engine_name();
	// the number of the version only (the day and the time the engine was built would read as a clock)
	if (!app.eng_[0].version.empty()) eng += L" " + app.eng_[0].version.substr(0, app.eng_[0].version.find(L' '));
	eng += L"  Lv" + std::to_wstring(app.level_);
	if (!app.eng_[0].alive && !app.eng_[0].error.empty()) eng += L"  " + lang::t("bar.book_name");
	else if (!app.eng_[0].alive && !app.eng_[1].alive) eng += L"  " + lang::t("bar.no_engine");
	else if (app.eng_[0].alive && app.eng_[0].old) eng += L"  " + lang::t("bar.old_engine");
	else if (app.use_book_ && app.eng_[0].alive && !app.eng_[0].loaded) eng += L"  " + lang::t("bar.loading");
	if (!app.use_book_) eng += L"  " + lang::t("bar.book_off");
	if (app.book_save_failed_) eng += L"  " + lang::t("bar.book_unsaved");
	if (const std::wstring game = play_bar_text(app); !game.empty()) parts.push_back(game);
	parts.push_back(eng);
	float x = L.bar.left + 10 * L.scale;
	for (size_t i = 0; i < parts.size(); ++i) {
		const float tw = gx.text_width(parts[i], f);
		gx.draw_text(parts[i], f, rect_f(x, L.bar.top, x + tw + 2, L.bar.bottom), th.text, false);
		x += tw + 12 * L.scale;
		dc->draw_line({x, L.bar.top + L.row * 0.25f}, {x, L.bar.bottom - L.row * 0.25f}, gx.brush(th.line), 1.0f);
		x += 12 * L.scale;
	}
	// the legend of the book's accuracy: weak -> strong (or that it is not computed)
	const std::wstring &title = lang::t("bar.accuracy"), &weak = lang::t("bar.weak"), &strong = lang::t("bar.strong");
	const float r = std::round(L.font * 0.36f), step = r * 2.6f;
	const float need = gx.text_width(title, f) + gx.text_width(weak, f) + gx.text_width(strong, f) + 8 * step + 40 * L.scale;
	if (!app.precision_) {
		for (auto &lr : app.legend_rects_) lr = {};
		const std::wstring &off = lang::t("bar.precision_off");
		const float tw = gx.text_width(off, f);
		if (x + tw + 20 * L.scale <= L.bar.right)
			gx.draw_text(off, f, rect_f(L.bar.right - tw - 12 * L.scale, L.bar.top, L.bar.right, L.bar.bottom), th.text_dim, false);
	} else if (x + need <= L.bar.right) {
		float lx = L.bar.right - need;
		const float cy = (L.bar.top + L.bar.bottom) / 2;
		const float tw = gx.text_width(title, f);
		gx.draw_text(title, f, rect_f(lx, L.bar.top, lx + tw + 2, L.bar.bottom), th.text_dim, false);
		lx += tw + 10 * L.scale;
		const float ww = gx.text_width(weak, f);
		gx.draw_text(weak, f, rect_f(lx, L.bar.top, lx + ww + 2, L.bar.bottom), th.text_dim, false);
		lx += ww + 6 * L.scale;
		for (int k = 0; k < 8; ++k) {
			const PointF c{lx + r + k * step, cy};
			stage_dot(gx, th, k, c, r);
			app.legend_rects_[k] = {c.x - step / 2, L.bar.top, c.x + step / 2, L.bar.bottom};
		}
		lx += 8 * step + 2 * L.scale;
		gx.draw_text(strong, f, rect_f(lx, L.bar.top, lx + gx.text_width(strong, f) + 2, L.bar.bottom), th.text_dim, false);
	} else {
		for (auto &lr : app.legend_rects_) lr = {};
	}
	// the meaning of a stage under the mouse
	if (app.hover_stage_ >= 0) {
		const std::wstring s = stage_meaning(app, app.hover_stage_);
		const float tw = gx.text_width(s, f) + 20 * L.scale;
		const RectF &lr = app.legend_rects_[app.hover_stage_];
		float left = std::min((lr.left + lr.right) / 2 - tw / 2, L.bar.right - tw - 4);
		left = std::max(4.0f, left);
		const RectF box{left, L.bar.bottom + 4 * L.scale, left + tw, L.bar.bottom + 4 * L.scale + L.row};
		rounded(gx, box, 6 * L.scale, th.panel2);
		dc->draw_rounded(round_rect(box, 6 * L.scale, 6 * L.scale), gx.brush(th.line), 1.0f);
		gx.draw_text(s, f, rect_f(box.left + 10 * L.scale, box.top, box.right, box.bottom), th.text, false);
	}
}

std::wstring learn_bar_text(const App &app, const std::wstring &elapsed)
{
	std::wstring txt = lang::f(app.learn_keeps_book_ ? "devexp.bar" : "learn.bar", {engine_text(app.learn_cmd_), app.learn_progress_, elapsed});
	if (app.queue_running_) txt += L"　" + lang::f("queue.left", {std::to_wstring(app.learn_queue_.size())});
	return txt;
}

void draw_log(App &app)
{
	const Theme &th = theme(app.design_);
	Gfx &gx = app.gfx_;
	auto *dc = gx.dc();
	const Layout &L = app.lay_;
	dc->fill_rect(L.log, gx.brush(th.panel));
	dc->draw_line({L.log.left, L.log.top + 0.5f}, {L.log.right, L.log.top + 0.5f}, gx.brush(th.line), 1.0f);
	TextFormat *f = gx.text(L.font_s, false);
	const float rh = std::round(L.font_s * 1.6f);
	// the learning in progress, on the right of the row
	float right = L.log.right - 10 * L.scale;
	auto elapsed = [](std::chrono::steady_clock::time_point t0) {
		const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
		wchar_t el[32];
		swprintf(el, 32, L"%lld:%02lld", static_cast<long long>(s / 60), static_cast<long long>(s % 60));
		return std::wstring(el);
	};
	std::wstring busy;  // the save of the book, the tool, the background job, the script
	if (app.book_saving_) busy += lang::f("save.bar", {elapsed(app.save_t0_)});
	if (app.tool_busy_) busy += (busy.empty() ? L"" : L"　") + lang::f("tool.bar", {app.tool_label_, elapsed(app.tool_t0_)});
	if (app.task_busy_) busy += (busy.empty() ? L"" : L"　") + lang::f("task.bar", {app.task_label_, elapsed(app.task_t0_)});
	if (!app.script_.empty() || app.script_wait_ != App::ScriptWait::None)
		busy += (busy.empty() ? L"" : L"　") + lang::f("script.bar", {std::to_wstring(app.script_.size())});
	if (!busy.empty()) {
		const float tw = std::min(gx.text_width(busy, f) + 4, (L.log.right - L.log.left) * 0.45f);
		const RectF r{right - tw, L.log.bottom - rh - 2 * L.scale, right, L.log.bottom - 2 * L.scale};
		gx.draw_text(busy, f, r, th.accent);
		right = r.left - 10 * L.scale;
	}
	if (app.learning_) {
		const std::wstring txt = learn_bar_text(app, elapsed(app.learn_t0_));
		const float tw = std::min(gx.text_width(txt, f) + 4, (L.log.right - L.log.left) * 0.6f);
		const RectF r{right - tw, L.log.bottom - rh - 2 * L.scale, right, L.log.bottom - 2 * L.scale};
		gx.draw_text(txt, f, r, th.accent);
		right = r.left - 10 * L.scale;
	}
	if (!app.log_open_) {
		gx.draw_text(app.status_, f, rect_f(L.log.left + 10 * L.scale, L.log.top, right, L.log.bottom), th.text_dim);
		return;
	}
	float y = L.log.bottom - rh - 4 * L.scale;
	for (auto it = app.log_.rbegin(); it != app.log_.rend() && y >= L.log.top; ++it, y -= rh)
		gx.draw_text(*it, f, rect_f(L.log.left + 10 * L.scale, y, L.log.right - 10 * L.scale, y + rh), th.text_dim);
}

}  // namespace ng
