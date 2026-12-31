// The main window: menu, the information bar, the board, the right panel (tabs, the range row, the table of
// moves, the graph) and the log. Split over app.cpp (window, layout, drawing), app_input.cpp (keys, mouse,
// menu commands) and app_engine.cpp (the engines and their answers).
#pragma once


#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "analysis.h"
#include "bookpeek.h"
#include "engine.h"
#include "game.h"
#include "gamelist.h"
#include "gfx.h"
#include "ini.h"
#include "keys.h"
#include "openings.h"
#include "platform.h"
#include "stop.h"
#include "theme.h"

namespace ng {

inline constexpr UINT WM_ENGINE = WM_APP + 1;
// the wParam of WM_ENGINE: the role of the engine (3 bits) and the number of its start
inline WPARAM engine_tag(int role, unsigned generation) { return static_cast<WPARAM>(role) | (static_cast<WPARAM>(generation) << 3); }
// the commands that set a line on an engine: "setboard <start>", then "play <moves>" when there are moves
std::string line_commands(const Position &start, const std::string &moves);
// app_learn.cpp: whether the commands (one or more lines) may make the main engine put a new file in the place of its
// book file: "book save" (to the book file or another; "b save", in any case) and its end ("quit", "q", "exit", "eof"),
// where it saves the book when it has changed
bool replaces_book_file(std::string_view commands);
// app_tools.cpp: files and small windows
std::wstring file_name(const std::wstring &p);  // the name without its folders
// a name as it is with a drive or "\\" at its start, else in the folder `base`
std::wstring absolute(const std::wstring &base, const std::string &name);
// a filter of the file dialogs: the words, the patterns, then all files
std::wstring file_filter(const char *key, const wchar_t *patterns);
// one number from a small window (nullopt: cancelled)
std::optional<int> ask_number(HWND owner, const std::wstring &title, const std::wstring &label, int value, int lo, int hi,
                              const std::wstring &note = {});
inline constexpr UINT WM_TASK = WM_APP + 2;  // a background job has ended
inline constexpr UINT WM_SCRIPT = WM_APP + 3;  // the command script goes on (after the work that it waited for)
inline constexpr UINT WM_REDUCE = WM_APP + 4;  // the count of book reduce has come (asked after the lines of the engine are read)
inline constexpr UINT WM_BOOK_PEEK = WM_APP + 5;  // a position was looked up in the book file (the main engine is reading it)
inline constexpr UINT WM_FRAME = WM_APP + 7;  // the last frame has gone to the screen: what waited for it is drawn (Gfx::frame_ready)
inline constexpr UINT WM_EVAL_WARN = WM_APP + 6;  // an engine reads an eval file not made for it (a box after the lines are read)
// the timers of the main window
inline constexpr UINT_PTR kTimerAnim = 1;
inline constexpr UINT_PTR kTimerWatch = 2;     // the engines are watched every 5 seconds
inline constexpr UINT_PTR kTimerScript = 3;    // a script waiting for the analysis of the position looks again
inline constexpr UINT_PTR kTimerCom = 4;       // a book move after a short wait, or the book analysis waited for
inline constexpr UINT_PTR kTimerClock = 5;     // the time of the game, every second
inline constexpr UINT_PTR kTimerNextGame = 6;  // the next game of the computer against itself
inline constexpr UINT_PTR kTimerSave = 7;      // the end of the main engine saving its book is looked for (watch_save)
inline constexpr UINT_PTR kTimerLoadBox = 8;   // the box saying a file saved on the way was not loaded (after the lines are read)

// menu commands
namespace cmd {
enum : int {
	NewGame = 1000,
	Undo,
	Redo,
	ToStart,
	ToEnd,
	PlayFree = 1010,
	PlayHumanBlack,
	PlayHumanWhite,
	PlayEngines,
	PlayEngineMove,
	PlayTakeBack,
	PlayStop,
	PlayLevel,
	OpeningSearch,
	OpeningBest,
	OpeningWide,
	OpeningSettings,
	PlayClock,
	PlayPonder,
	PlayEndSettings,
	PlayKeepHash,
	ShowEval = 1100,
	Recompute,
	Backward,
	Forward,
	BackgroundOff,
	PrecisionOn,
	LevelChoose,
	UmiBest,
	UmiLoss,
	UmiOff,
	CountOn,
	CompareOn = 1120,
	UseBook = 1200,
	ReloadBook,
	BaseDeviate,
	BaseDeviate2,
	BaseDeviate3,
	BookInfo,
	OpenBook,
	ExportMissing,
	ExportBest,
	ExportDeviate,
	RecentBook0 = 1250,  // + index of the recent books (up to 8)
	LearnDeviate = 1300,
	LearnDeviate2,
	LearnDeviate3,
	LearnEnhance,
	LearnLeafExpand,
	LearnFill,
	LearnFill2,
	LearnPlay,
	LearnStore,
	LearnAdd,
	LearnLearn,
	LearnCheck,
	LearnNegamax,
	LearnFix,
	LearnCorrect,
	LearnLeafRecalc1,
	LearnLeafRecalc2,
	LearnLeafRecalc3,
	LearnLeafRecalc4,
	LearnMerge,
	LearnSubtree,
	LearnPrune,
	LearnReduce,
	LearnExport,
	LearnImport,
	LearnExtract,
	BookNewEmpty,
	BookSave,
	BookSaveAs,
	BookDepth,
	BookProblem,
	EngineCommand,  // the command box: any command for the main engine
	LearnJobLast = EngineCommand,
	LearnStop = 1350,
	LearnContinue,
	LearnSettings,
	QueueMissing,
	QueueStart,
	QueueClear,
	BookShowInfo = 1270,  // answered at once, beside the analyses
	BookShowStats,
	BookShowPosition,
	EngineNikque = 1400,
	EngineNewedax,
	RestartEngines,
	EngineVersion,
	ToolSolve = 1420,
	ToolBench,
	ToolCount,
	ToolPerft,
	ToolEstimate,
	ToolStop,
	BaseConvert = 1440,
	BaseUnique,
	BaseCompare,
	BaseCheck,
	BaseCorrect,
	BaseComplete,
	BaseProblem,
	BaseTofen,
	CopyMoves = 1500,
	PasteMoves,
	FixRecord,
	CopyBoardText,
	CopyObf,
	CopyBitDecimal,
	CopyBitHex,
	CopyBitNtest,
	ImportPosition,
	EditBoard,
	EditDone,
	EditCancel,
	EditSide,
	EditClear,
	EditInitial,
	EstimateLine,
	Screenshot,
	SaveBoardImage,
	RunScript,
	StopScript,
	DesignStandard = 1600,
	DesignPaw,
	EffectsOn,
	EffectsSubdued,
	EffectsOff,
	TopStrong,
	TopNormal,
	TopWeak,
	TogglePanel,
	ToggleLog,
	TabMoves,
	TabBook,
	TabRecord,
	TabList,
	TabTree,
	MoveNumbers,
	RotateNext,
	SaveLog,
	DesignToggle,
	PvOnBoard,
	OpeningMarks,
	BookmarksShow,
	RecordBoxShow,
	UpperMoves,
	GraphEndShow,
	Decimals,
	Rotate0 = 1640,  // + symmetry 0..7
	CellInfoNone = 1650,
	CellInfoPositions,
	CellInfoLevel,
	CellInfoStage,
	CellInfoUmi,
	OpenConfig = 1700,
	RangeSettings,
	LangJa,
	LangEn,
	LangZhHans,
	LangZhHant,
	HelpKeys = 1800,
	HelpAbout,
	ListOpen = 1900,
	ListAdd,
	ListSave,
	ListAddGame,
	ListSort,
	ListUnique,
	ListTruncate,
	ListShuffle,
	ListNormalize,
	ListScatter,
	ListDelete,
	ListClear,
	ListStartPly,
	ListFromBook,
	ListPrev,
	ListNext,
	ListReload,
	ListSearch,
	ListSearchClear,
	TaskCancel,
	KeepNow = 1950,
	KeptShow,
	KeptCompare,
	KeptDelete,
	KeptClear,
};
}

enum class Effects : int { On = 0, Subdued = 1, Off = 2 };
// how much of its effects the top stage (7) shows
enum class TopEffect : int { Strong = 0, Normal = 1, Weak = 2 };
enum class Tab : int { Moves = 0, Book = 1, Record = 2, List = 3, Tree = 4, Count };
// the small number at the lower left of a move's square
enum class CellInfo : int { None = 0, Positions, Level, Stage, Umi };
enum class EngineKind : int { Nikque18 = 0, Newedax = 1 };
// the section of config.ini and the folder of an engine (up to 0.2.0 the C version was "nikque18")
std::wstring hundredths_text(int v);  // a value in 1/100 disc: "1.62", "-0.30"
inline const char *engine_section(EngineKind k) { return k == EngineKind::Newedax ? "newedax" : "nikque"; }
enum class UmiMode : int { Best = 0, Loss = 1, Off = 2, Range = 3 };
enum class Column : int { Move, Value, Stage, Missing, Positions, Level, Umi, Compare, Count };
// who plays in a game: people only (free), a person and the computer, the computer on both sides
enum class PlayMode : int { Free = 0, HumanBlack, HumanWhite, Engines };
// the opening moves of the computer: searched, the best book move, a book move drawn within a width
enum class Opening : int { Search = 0, BookBest, BookWide };

// the names of the settings in config.ini and in the script commands, in the order of their values
inline constexpr const char *kDesignNames[] = {"standard", "paw"};
inline constexpr const char *kEffectsNames[] = {"on", "subdued", "off"};
inline constexpr const char *kTopEffectNames[] = {"strong", "normal", "weak"};
inline constexpr const char *kTabNames[] = {"moves", "book", "record", "list", "tree"};
inline constexpr const char *kCellInfoNames[] = {"none", "positions", "level", "stage", "umi"};
inline constexpr const char *kUmiNames[] = {"best", "loss", "off", "range"};
inline constexpr const char *kOpeningNames[] = {"search", "best", "wide"};
inline constexpr const char *kLanguages[] = {"ja", "en", "zh-Hans", "zh-Hant"};  // the codes, in the order of the menu
static_assert(std::size(kTabNames) == static_cast<size_t>(Tab::Count));
// the place of `name` among `names` (-1: none)
template <size_t N>
int name_index(const char *const (&names)[N], std::string_view name)
{
	for (size_t k = 0; k < N; ++k)
		if (name == names[k]) return static_cast<int>(k);
	return -1;
}

struct Layout {
	float scale = 1;
	float font = 14, font_s = 11, row = 24;
	RectF bar{}, board_area{}, panel{}, log{};
	RectF opening{};  // the row of the opening name under the board (empty without names)
	// board: whole pixels
	int cell = 40, line = 1, frame = 2;
	int bx = 0, by = 0, board_px = 0;  // top left of the frame, size with the frame
	bool panel_below = false;
	RectF tabs{}, range{}, table{}, bookmarks{}, splitter{}, graph{}, panel_split{};
	RectF record{}, record_text{}, record_copy{}, record_paste{};  // the row of the moves as text, above the graph
	float graph_room = 0;  // the height the table and the graph share (graph_ratio_ is of it)
	struct Field {
		RectF box{}, track{};
	} fx, fy;

	RectF cell_rect(int sq) const
	{
		const float x = static_cast<float>(bx + frame + line + (sq & 7) * (cell + line));
		const float y = static_cast<float>(by + frame + line + (sq >> 3) * (cell + line));
		return {x, y, x + cell, y + cell};
	}
	int square_at(float x, float y) const;
};

// a point in a rectangle of the layout (its left and top edges are in it, its right and bottom edges are not)
inline bool inside(const RectF &r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
inline bool inside(const RectF &r, POINT p) { return inside(r, static_cast<float>(p.x), static_cast<float>(p.y)); }

// what one square shows
struct CellView {
	int stone = 0;          // 0 empty, 1 black, 2 white
	bool last = false;
	bool has_value = false;
	int value = 0;
	std::optional<int> value_100;  // the value with its decimals (1/100 disc), when they are shown and known
	char bound = 0;
	int stage = 0;
	int level = 0;          // the small "Lv" of stage 0 (0: none)
	bool exact = false;     // a search to the end
	bool pending = false;   // the value is being computed
	bool best = false, good = false, selected = false;
	bool fixed_bad = false;   // the move of the fixed record here loses against the best move
	bool fixed_mark = false;  // the fixed record goes another way here than the game
	bool improved = false;  // the value came back from the next position (backward analysis): a star by the level
	int pv_num = 0;          // 1.. : this square is in the expected line of the move under the mouse
	int pv_side = 0;         // the side who plays it there (0 black, 1 white)
	int number = 0;          // the number of the move that put the disc here (numbers shown)
	int opening = 0;         // this move leads on the way to an opening (1) or to an opening (2)
	std::wstring info;       // the small number at the lower left (the setting of the squares)
};

struct EngineSlot {
	EngineProcess proc;
	bool alive = false;
	bool lost = false;                 // a command could not be written (it has ended): its end is still taken when it comes
	bool loaded = false;               // the first answer came (the book is read: an engine reads no command before)
	std::optional<PosKey> board;       // the position the engine has (setboard)
	unsigned generation = 0;           // counts the starts: messages of a process closed before are ignored
	int ping_id = 0;                   // the echo marker the engine has not answered yet (watch)
	std::chrono::steady_clock::time_point ping_sent{};
	std::wstring version;              // from "Edax version ..."
	int probe_id = 0;                  // "stop id=<n>" sent first, not answered yet ("@cancel id=<n>": the book analyses are known)
	bool old = false;                  // the version came before that answer: an engine without the book analyses
	bool exports = false;              // that answer has "export=1": book deviate ... export (an older engine would expand the book)
	std::wstring error;
	std::string open;                  // the first part of a line cut by an analysis line, waiting for its rest
	std::wstring book_arg;             // the book name given to the engine (it names its files saved on the way after it)
	bool book_changed = false;         // a command that may change the book was sent: the engine saves the book as it ends
};

struct MissingList {
	PosKey pos{};
	int sq = kNoMove;
	std::string params;
	bool asked = false, done = false;
	int count = 0, stage = -1;
	std::vector<MissingLine> lines;
};

// a request to the main engine, by id
struct Request {
	enum Kind { Book, Values, Count, Levels, Graph, Missing, Best, BestExport, FindLine, ListBook, ListBookAdd, ReduceCount } kind;
	PosKey pos;
	std::string params;  // the book settings asked with (book_params, Book and Graph)
	std::vector<std::string> book_lines = {};
	std::vector<BookMoveEval> previous_book_moves = {};
	bool previous_book_begun = false, previous_in_book = false;
};

class App {
public:
	App() = default;
	~App();  // (the window is gone by then)
	App(const App &) = delete;
	App &operator=(const App &) = delete;
	int run(HINSTANCE inst, int show);
	// the shared parts of run(): before the window is made (the folders, config.ini), and after it is shown (the
	// engines, the startup script)
	bool prepare();
	void started();
	// the timers of the window (kTimer...): `id` comes to the window every `ms`
	void set_timer(UINT_PTR id, UINT ms);
	void kill_timer(UINT_PTR id);
	// a message to the window, handled when the window gets to it (WM_TASK, WM_SCRIPT, ...)
	void post(UINT msg);
	// the window takes input (no message box or other modal window is open over it)
	bool window_enabled() const;
	int message(const std::wstring &text, UINT flags);  // a message box with the title of the app (MessageBoxW)
	// tests: the message boxes and dialogs answered without being shown
	std::function<int(const std::wstring &, UINT)> message_hook_;
	std::function<std::wstring(const std::wstring &)> pick_open_hook_, pick_save_hook_;
	std::function<std::optional<int>(const std::wstring &)> number_hook_;
	LRESULT proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

	// ---- state (shared by the app_*.cpp files)
	HWND hwnd_ = nullptr;
	HINSTANCE inst_ = nullptr;
	std::wstring exe_dir_, ini_path_, temp_dir_;
	WriteGuard write_guard_{[this](const std::wstring &path, bool allow_own_book) { return book_conflict(path, !allow_own_book).empty(); }};
	FileLock temp_lock_;  // held on temp_dir_\.lock while running so other windows never delete it
	Ini ini_;
	KeyMap keys_;
	Gfx gfx_;
	Layout lay_;
	Game game_;
	AnalysisCache cache_;
	Openings openings_;
	bool show_opening_ = true;
	RectF opening_rect_{};   // the opening name under the board (a click hides it)
	// the small menus of book commands (greyed as a whole while the book is learning)
	MenuRef book_menu_ = nullptr, keep_menu_ = nullptr, learn_menu_ = nullptr, leaf_menu_ = nullptr;

	Design design_ = Design::Standard;
	Effects effects_ = Effects::On;
	TopEffect top_effect_ = TopEffect::Normal;
	Tab tab_ = Tab::Moves;
	bool show_eval_ = true;
	bool use_book_ = true;
	bool panel_hidden_ = false;
	bool log_open_ = false;
	float panel_w_ = 420;      // at 96 DPI
	float graph_ratio_ = 0.34f;
	int level_ = 21;
	int threads_ = 0;          // 0: all logical CPUs
	UmiMode umi_ = UmiMode::Best;
	int loss_x_ = 2, loss_y_ = 4;
	int umi_lo_ = -64, umi_hi_ = 64;  // the range of values of the umigame numbers (UmiMode::Range)
	int umi_depth_ = 60;             // the last ply the umigame numbers go to
	std::string base_ = "deviate";
	std::string stages_ = "1/1,2/2,3/3,4/4,5/5";
	bool count_ = true;        // ask the number of positions (heavier)
	EngineKind kind_ = EngineKind::Newedax;  // (the default from 0.4.1; before, nikque)
	bool search_engine_ = true;
	bool backward_ = true;     // backward analysis of the game (and searching its positions in the background)
	bool forward_ = false;     // the positions of the game searched in the background from the start (no values going back)
	bool precision_ = true;    // the precision stages of the book (book moveinfo parts=stage)
	bool pv_on_board_ = false; // the expected line of the move under the mouse drawn on the board
	bool opening_marks_ = true; // the moves on the lines of the openings are marked on the board
	bool background_paused_ = false;  // "stop the background work": nothing starts again before the position changes
	bool bookmarks_shown_ = true;     // the row of the pictures of the bookmarks (kept lines) above the graph
	bool record_box_ = true;          // the row of the moves as text above the graph
	bool decimals_ = false;           // the values of the search with two decimals, when the engine gives them (Heath)
	bool upper_moves_ = false;        // the moves given out as text in capitals (F5D6)
	bool learn_keeps_book_ = false;   // the command of the main engine does not change the book (book deviate ... export; set by start_learning_at)
	std::wstring devexp_file_;        // the file of the last export of the lines of book deviate
	bool graph_end_ = true;           // the graph shows the ranges the level reads to the end (lines and bands)
	HWND record_edit_ = nullptr;      // its text box, a child of the window
	WNDPROC record_edit_proc_ = nullptr;  // the window procedure of the text box before ours
	std::wstring record_shown_;       // the moves the text box was given last
	HFONT record_font_ = nullptr;
	int record_font_px_ = 0;
	HBRUSH record_brush_ = nullptr;
	COLORREF record_brush_color_ = 0;
	int record_hover_ = 0;            // the button under the mouse: 1 copy, 2 paste
	bool record_resume_ = false;      // it had the keys when they went to another window: they come back to it

	// engines: [0] main (reads the book), [1] search only (no book), [2] tools (started for one job, no book),
	// [3] play (the moves of the computer in a game, no book), [4] compare (the other engine, search only)
	EngineSlot eng_[5];
	// the main engine saving its book as it ends (close_main_engine): the window answers meanwhile, and what was asked
	// (the window closed, the engines started again) is done after its end
	bool book_saving_ = false;
	std::chrono::steady_clock::time_point save_t0_{};
	long long save_shown_s_ = -1;       // the seconds of the save shown in the log row
	std::function<void()> after_save_;
	// what the main engine said of the save while it ended: an ERROR line, "@save ok=<0|1>" (-1: not said)
	bool save_error_line_ = false;
	int save_said_ = -1;
	bool book_save_failed_ = false;     // the last save of the book as the main engine ended failed (or its end was not normal)
	bool closing_ = false;              // the window closes (WM_CLOSE): after the save of the book when there is one
	BookPeek book_peek_;           // the book file looked up while the main engine reads it
	unsigned book_peek_generation_ = 0;  // answers of a lookup started before are not taken
	std::optional<u64> book_bytes_;      // the size of the book file when the main engine started (none: no file)
	bool tool_busy_ = false;
	int tool_end_id_ = 0;
	std::wstring tool_label_;
	std::chrono::steady_clock::time_point tool_t0_{};
	int hash_bits_ = 0;        // hash-table-size given to the engines (0: their own)
	int next_id_ = 0;          // the number of the last request (new_id)
	std::unordered_map<int, Request> requests_;
	std::unordered_set<int> stopped_;  // requests stopped whose answer has not ended yet: their numbers stay taken
	int book_id_ = 0, count_id_ = 0, levels_id_ = 0, best_id_ = 0;   // running on the main engine
	int values_id_ = 0;        // the values of the book moves of a position, asked before its stages
	bool stages_held_ = false; // the other analyses of the position shown are asked when the values have come
	std::wstring best_file_;   // the file the best lines are written to (book bestlines file=)
	int graph_id_ = 0;         // the book analysis of another position of the game (for the graph), one at a time
	int missing_id_ = 0;
	MissingList missing_;
	int missing_scroll_ = 0;
	std::vector<std::pair<int, RectF>> missing_rects_;  // book tab: index of the line
	// the fixed record (compared with the game)
	std::vector<int> fixed_;
	Position fixed_start_{};
	bool fixed_on_ = false;
	// files prepared in the temporary folder before a job starts: bound to the job when it starts (commit_job_files),
	// else cancelled (only its own) when the preparation ends without starting the job
	struct PendingMove {
		std::wstring from, to;
		int role;
		bool replace = false;  // FileUse::Replace
		bool failed = false;   // the job said an error
		bool book_text = false;  // export format ends with a depth record
		bool optional = false;  // a name not there, given to a command that may not write it: none written is no failure
		std::wstring also_from, also_to;  // moved first, with it (the players of a WThor file)
		std::wstring temp_dir;  // folder in temp_dir_ made for this file
		int job = 0;  // 0: unbound (direct tests), else tool_end_id_ / learn_end_id_ of the job that owns it
		std::unique_ptr<FileLock> players_lock;
		bool direct = false;  // FileUse::Direct（今の book への保存が一時フォルダーを通る場合がある）
	};
	struct TempRead {
		std::vector<std::wstring> files;  // temporary copies (the file itself, and WTHOR.JOU / WTHOR.TRN for .wtb)
		std::wstring temp_dir;            // folder in temp_dir_ made for this file (empty when none)
		std::wstring source;              // original file path (for recreating temp copies when continuing learning)
		std::string engine_name;          // temp path passed to the engine in the command
		int role = 0;
		int job = 0;  // 0: unbound (direct tests), else tool_end_id_ / learn_end_id_ / load_wait_.end_id
	};
	struct ActiveWrite {
		std::wstring path;  // destination file (or sibling WTHOR.JOU) reserved while a job writes to it
		int role = 0;
		int job = 0;
	};
	struct JobFiles {
		std::vector<std::wstring> direct_reads;  // 一時コピーを作らず道具に渡す入力
		std::vector<PendingMove> moves;
		std::vector<TempRead> reads;  // read-only copies: deleted on cancel or after the job ends
		std::vector<std::wstring> writes;  // destination paths reserved once committed
		JobFiles() = default;
		JobFiles(const JobFiles &) = delete;
		JobFiles &operator=(const JobFiles &) = delete;
		JobFiles(JobFiles &&other) noexcept = default;
		JobFiles &operator=(JobFiles &&other) noexcept
		{
			if (this != &other) {
				cancel();
				direct_reads = std::move(other.direct_reads);
				moves = std::move(other.moves);
				reads = std::move(other.reads);
				writes = std::move(other.writes);
			}
			return *this;
		}
		~JobFiles() { cancel(); }
		void cancel();
		void release()
		{
			direct_reads.clear();
			moves.clear();
			reads.clear();
			writes.clear();
		}
	};
	// book learning on the main engine
	bool learning_ = false;
	int learn_end_id_ = 0;
	// "book load" of a file saved on the way, before the learning goes on from it (continue_learning): the learning
	// starts when the engine has said the file was loaded ("@load ok=1", then the marker "echo M<load_end_id_>")
	struct LoadWait {
		int end_id = 0;          // 0: none
		int said = -1;           // "@load ok=<0|1>" (-1: not said: an engine before it)
		bool error = false;      // an ERROR line came meanwhile
		std::wstring file;
		std::string command;     // the learning to go on with (empty: the file is only loaded)
		std::string started;     // last_started of the learning, kept as it was
		JobFiles resume_files;   // recreated read-only temp copies for `command`, committed when learning starts
	} load_wait_;
	void load_answered(bool ended);  // the marker after "book load" came (or the engine ended): the learning, or why not
	std::wstring load_box_;          // the text of the box of kTimerLoadBox
	bool learn_replaces_book_ = false;  // the command may replace the book file: the file is not looked up until it ends
	bool learn_options_waiting_ = false;  // the learning settings changed while it learned: sent when it has ended
	unsigned learn_options_sent_ = 0;     // those sent to the main engine since it started (a bit each, in the order of the window)
	std::string learn_cmd_;
	std::wstring learn_progress_;
	std::chrono::steady_clock::time_point learn_t0_{};
	// the learning queue: jobs done one after another
	struct LearnJob {
		Position start;
		std::string moves;    // from the start, passes as "pa"
		std::string command;  // lines
	};
	std::deque<LearnJob> learn_queue_;
	bool queue_running_ = false;
	// book reduce: the positions kept and removed are counted first (book reducecount), then the command runs as a
	// learning command from the same position. The count goes when the background work stops and when the main engine
	// closes (cancel_reduce), also after its answer has come.
	struct ReduceJob {
		enum State { None, Counting, Counted, Unknown, NotInBook, Deep, Damaged, Stopped } state = None;
		int id = 0;                // the count asked of the main engine
		int x = 2, y = 4;
		bool initial = true;       // from the initial position (else from the position shown)
		bool ask = true;           // asked in a message box before the book changes (not in a script)
		bool damaged = false;      // the engine found a damaged book ("@error id=<id> damaged=1")
		Position start{};          // the command runs after `moves` from `start`
		std::string moves;
		long long kept = 0, removed = 0, positions = 0;
	};
	ReduceJob reduce_;
	int reduce_epoch_ = 0;         // one more each time the counts go (a count asked in a message box is then not used)
	// search engine: the hint in progress
	int marker_id_ = 0;
	bool hint_busy_ = false, hint_accept_ = false;
	PosKey hint_pos_{};
	int hint_level_ = 0;
	bool hint_background_ = false;  // the hint in progress is for another position of the game
	int hint_end_id_ = 0;            // the marker sent after the hint
	std::vector<LineEval> line_;    // computed with each full drawing
	int engine_level_[5] = {0, 0, 0, 0, 0};

	// the board
	int orient_ = 0;               // the symmetry the game is shown in (from the game as it came)
	bool move_numbers_ = false;    // the numbers of the moves on the discs
	CellInfo cell_info_ = CellInfo::None;
	bool editing_ = false;         // setting up a position
	Position edit_pos_{};
	int findline_id_ = 0;          // book findline asked of the main engine
	Position findline_target_{};
	int findline_sym_ = 0;         // the symmetry of the target asked (0, or 1 for the other start position)
	bool findline_found_ = false;

	// the game list
	GameList list_;
	int list_index_ = -1;          // the game of the list on the board
	int list_start_ply_ = -1;      // a game from the list opens after this many moves (-1: at its end)
	std::wstring list_file_;
	int list_scroll_ = 0;
	std::vector<ListHit> hits_;    // the games where the position searched appears
	bool hits_shown_ = false;
	int list_book_limit_ = 10000;     // the lines of the book read into the list, at most
	Position list_book_start_{};
	int list_book_id_ = 0;            // the book lines asked of the main engine
	std::vector<std::pair<int, RectF>> list_rects_;
	// the kept lines (no limit), saved next to the exe
	struct Kept {
		Position start;
		std::vector<int> moves;    // with the passes
		int cursor = 0;
		long long time = 0;        // seconds since 1970
		bool asked = false;        // bookmarked by the user (else kept by itself when another game came: its place follows)
	};
	std::vector<Kept> kept_;
	int kept_sel_ = -1;
	int kept_scroll_ = 0;      // the first bookmark shown in their row
	int kept_hover_ = -1;      // the bookmark under the mouse
	std::vector<std::pair<int, RectF>> kept_rects_;

	// the tree of the book lines from a position (the root): the game up to the root, and the nodes open, each
	// as its moves from the root (no passes)
	Game tree_base_;
	bool tree_set_ = false;
	std::set<std::vector<int>> tree_open_;
	int tree_scroll_ = 0;
	struct TreeRow {
		std::vector<int> path;  // the moves from the root to the position after this row's move
		RectF rect{}, arrow{};
		bool can_open = false;
	};
	std::vector<TreeRow> tree_rows_;  // as drawn
	// the lines of the tree, depth first, as made last (draw_tree_tab): kept while the root, the open nodes and the
	// analyses (the cache's generation) are the same, so that a scroll or the mouse does not make them again
	struct TreeLine {
		int parent = -1;              // the line of the move before (-1: a move from the root)
		int depth = 0;
		int side = kBlack;            // the side that plays the move
		const MoveEval *m = nullptr;  // nullptr: the book analysis of the position is awaited / not in the book
		bool link = false, open = false, none = false;
	};
	std::vector<TreeLine> tree_lines_;
	std::optional<PosKey> tree_lines_root_;  // none: to be made
	std::set<std::vector<int>> tree_lines_open_;
	std::uint64_t tree_lines_generation_ = 0;

	// one background job at a time (work on the list, the search of a line); its end runs on the window's thread
	ng::jthread task_;
	bool task_busy_ = false;
	std::wstring task_label_;
	std::chrono::steady_clock::time_point task_t0_{};
	std::mutex task_mutex_;
	std::function<void()> task_done_;

	// the command script: lines run one after another; a line that starts work waits for its end
	struct ScriptLine {
		int depth;
		std::string text;
	};
	std::deque<ScriptLine> script_;
	enum class ScriptWait { None, Engine, Task, Learn, Tool, Analysis, FindLine, BookLines, Game, Com, Reduce } script_wait_ = ScriptWait::None;
	std::chrono::steady_clock::time_point script_until_{};
	std::wstring script_dir_;  // relative names in a script are from its folder
	bool script_quit_ = false;  // the window is closed by "quit" of a script

	// a game against the computer (the play engine searches its moves; book moves come from the book analyses)
	PlayMode play_mode_ = PlayMode::Free;
	int com_level_ = 21;
	Opening opening_ = Opening::BookBest;
	int opening_width_ = 2;          // BookWide: the loss of a book move drawn at most
	int opening_until_ = 60;         // book moves up to this move (number of discs - 4)
	int clock_minutes_ = 0;          // time of a side in a game (0: none)
	bool game_clock_ = false;        // the game was started with a time (a time set later counts from the next game)
	long long clock_left_ms_[2] = {0, 0};
	std::chrono::steady_clock::time_point clock_t0_{};
	int clock_side_ = -1;            // the side whose time runs (-1: none)
	bool ponder_ = false;            // the play engine searches the person's position meanwhile
	bool keep_hash_ = true;          // the play engine keeps its hash table from move to move (newedax: keep-hash)
	bool end_keep_ = true, end_list_ = false;
	int engine_games_left_ = 0;      // the computer on both sides: more games after this one
	bool com_once_ = false;          // one move of the computer asked (free play)
	PosKey com_once_pos_{};          // the position it was asked in (played there only)
	bool com_thinking_ = false;      // the play engine searches a move
	bool com_pondering_ = false;
	int com_marker_id_ = 0;          // the echo marker sent before the "go" in progress
	bool com_accept_ = false;        // its answer came: a move now is the answer of this "go"
	PosKey com_pos_{};
	int com_book_move_ = kNoMove;    // a book move to play when the timer comes
	bool game_end_done_ = false;     // the end of this game handled
	bool com_waiting_book_ = false;   // the book analysis of the position is waited for
	PosKey com_no_book_{};           // the position whose book analysis did not come in time: searched
	bool com_no_book_set_ = false;
	// the compare mode: the other engine (search only) beside the table
	bool compare_ = false;
	int cmp_marker_id_ = 0, cmp_end_id_ = 0, cmp_level_ = 0;
	bool cmp_busy_ = false, cmp_accept_ = false;
	PosKey cmp_pos_{};
	std::string lang_ = "ja";

	// interaction
	Column sort_col_ = Column::Value;
	bool sort_desc_ = true;
	int selected_sq_ = kNoMove;
	int hover_sq_ = kNoMove;
	int hover_stage_ = -1;         // the legend dot under the mouse
	POINT mouse_{};
	enum class Drag { None, Panel, Graph, SliderX, SliderY } drag_ = Drag::None;
	int edit_field_ = 0;           // 1 X, 2 Y being typed
	std::wstring edit_text_;
	std::chrono::steady_clock::time_point paste_armed_{};
	std::deque<std::wstring> log_;
	std::wstring status_;          // the line shown in the log row (hover, messages)

	// places found while drawing, for the mouse
	std::vector<std::pair<Column, RectF>> col_rects_;    // table header cells
	std::vector<std::pair<int, RectF>> row_rects_;       // table rows: square
	std::vector<std::pair<int, RectF>> record_rects_;    // record tab: number of moves
	std::vector<std::pair<int, RectF>> tab_rects_;
	RectF legend_rects_[8]{};
	RectF graph_plot_{};
	int table_scroll_ = 0;

	// animation
	bool animating_ = false;
	// drawings asked while the last frame had not gone to the screen yet: done when it has (WM_FRAME), the window
	// answering meanwhile
	bool frame_waits_ = false;       // the whole window
	bool anim_frame_waits_ = false;  // the moving squares
	bool log_frame_waits_ = false;   // the log row
	bool progress_changed_ = false;  // the progress of the learning in the log row, by the lines of the engine being read
	bool lines_wait_ = false;        // lines of the learning came while its progress waits for the screen: read after it
	std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
	bool active_ = true;
	int anim_fps_ = 20;        // frames a second of the moving effects (config.ini [view] fps, 5..60)
	int font_px_ = 0;          // text size at 96 DPI (config.ini [view] font; 0: by the window height)

	// ---- app.cpp
	bool init_temp_dir(bool (*create)(const std::wstring &) = make_dir);
	void cleanup_temp_dir();
	void load_config();
	bool save_config();  // false: config.ini could not be written (the log says so)
	// a name of a file or a folder in config.ini: as it is with a drive ("D:...") or "\\" at its start, else in the
	// folder of the exe (absolute(), as the names of the engines and the book)
	std::wstring from_exe_dir(const std::string &name) const;
	void build_menu();
	void update_menu();
	void layout();
	void paint();
	void paint_animation();
	void paint_bar();  // the bar at the top alone (the clock of a game each second)
	void paint_log();  // the log row alone (the progress of the learning: up to thousands of lines a second)
	void frame_came();  // WM_FRAME
	void invalidate() { invalidate_window(hwnd_); }
	void update_animation_timer();
	void prepare_glows();
	double now_s() const;
	CellView cell_view(int sq) const;
	std::vector<int> animated_cells() const;
	void log(const std::wstring &line);
	void set_status(const std::wstring &s);
	void set_window_icon();
	void set_language(const std::string &code);

	// ---- app_input.cpp
	void on_key(WPARAM vk);
	void on_char(wchar_t c);
	void on_mouse_down(int x, int y, bool right, bool dbl);
	void on_mouse_move(int x, int y);
	void on_mouse_up(int x, int y);
	void on_wheel(int x, int y, int delta);
	void on_command(int id);
	void do_action(Action a);
	void position_changed();
	void leave_engines_game();  // the person moves the board: the computer on both sides stops (as with the left arrow)
	void copy_moves();
	void paste_moves();
	bool paste_text(const std::string &utf8);  // moves, a board or bitboards; false when none
	std::wstring record_text() const;          // the moves up to the position shown, as they are given out
	void ask_book_values(std::string &out, const Position &p);
	bool values_apart() const { return precision_ || umi_ != UmiMode::Off; }  // the answer of book moveinfo may take long
	std::optional<Position> next_values();     // the next position whose values are wanted (the shown one is asked at once)
	bool book_held() const;                    // the main engine cannot answer book analyses for now
	void create_record_box();
	void place_record_box();                   // after the layout
	void sync_record_box(bool force = false);  // the text box follows the game, but not while it is typed in
	void leave_record_box();                   // the keys go back to the board (when they were in the text box)
	void record_focus_lost(HWND to);           // the keys leave the text box for `to`
	bool record_resumes();                     // the keys go back to the text box, the window having them again (once)
	bool record_take(const std::string &utf8); // as paste_text, from the row: the keys go back to the board after it
	void record_key(WPARAM vk);                // Enter and Esc in the text box
	LRESULT record_color(HDC dc);              // the colors of the text box
	void commit_edit();
	void set_loss(int x, int y);
	void choose_level();     // the window of the level of the evaluation (a slider, 0 to 60)
	void stop_background();  // the background work stops (the list job, the book analyses, the search of the game)
	void bookmark_menu(int x, int y);  // the menu of a bookmark (right click on its picture)
	std::vector<const MoveEval *> sorted_moves(const PosInfo &info) const;

	// ---- app_engine.cpp
	void start_engines();
	// the engines closed; `then` is done when the main engine has ended (after the save of its book: close_main_engine)
	void stop_engines(std::function<void()> then = {});
	void restart_engines();
	void restart_main_engine();    // the main engine alone (another book, the book read again)
	// the main engine closed ("quit"), then `then`; after a command that may change the book it saves the book as it
	// ends: it is waited for without a limit and without holding the window (said in the log and the log row)
	void close_main_engine(std::function<void()> then);
	void watch_save();             // kTimerSave: the main engine has ended, then what was asked
	void end_save(bool cut);       // the save of the book has ended (cut: the engine is ended now), then what was asked
	void ask_cut_save();           // the window closed again meanwhile: whether to end the engine now
	void close_window();           // WM_CLOSE: the settings saved, the engines closed, then the window
	// while the book learns, or while the main engine saves its book as it ends: says so (a message box) and returns
	// true (the main engine is then not used, closed nor started)
	bool refuse_while_book_busy();
	bool refuse_while_saving();    // while the main engine saves its book as it ends: says so and returns true
	void on_engine(WPARAM tag, LPARAM event);
	void request_analysis();
	void pump_graph();
	void request_book_peek();    // the positions to look up in the book file, the position shown first
	void book_peek_answers();    // the answers of the lookups (WM_BOOK_PEEK)
	void pump_search();
	void request_missing(std::string &out, const Position &p);
	int missing_target() const;
	bool missing_here() const;  // missing lines are listed, of the position shown
	void switch_book(std::wstring path);
	void export_missing();
	bool write_missing(const std::wstring &file);  // the missing lines listed, as games, to `file` (said in the log)
	void export_best();
	void export_deviate();  // the window of the lines of book deviate, deviate2, deviate3 to a file
	// the main engine can take an export (deviate: book deviate ... export) now, before and after its windows; else said
	// in a message box, false
	bool export_ready(bool deviate);
	// book deviate|deviate2|deviate3 <x> <y> export <file> <leaf|ends|all> on the main engine, from the position shown
	bool start_deviate_export(const std::string &base, int x, int y, const std::string &which, const std::wstring &file);
	// book bestlines loss=<loss> depth=<depth> solved=<follow|stop> which=<all|incomplete> file=<file> on the main engine,
	// from the position shown (false: not sent)
	bool start_best_export(int loss, int depth, const std::string &solved, const std::string &which, const std::wstring &file);
	// app_settings.cpp
	void open_range_settings();
	void open_learn_settings();
	// the texts of the window of the learning settings, in the order of the window: kept in config.ini, then sent
	void apply_learn_options(const std::vector<std::wstring> &texts);
	std::string learn_options_commands() const;
	std::string learn_option_value(const std::string &key) const;  // the value sent to the engine (empty: none)
	unsigned learn_options_with_value() const;
	bool engine_has_setting(std::string_view key) const;  // the settings files of the engine give it a value
	void send_learn_options();  // learn_options_commands() to the main engine (kept in learn_options_sent_)
	// app_learn.cpp
	std::wstring book_file() const { return book_file(kind_); }
	std::wstring book_file(EngineKind k) const;
	std::wstring book_conflict(const std::wstring &path, bool include_own = false,
	                           const std::vector<std::wstring> &inputs = {}) const;
	std::string recent_book(int i) const;
	std::wstring saved_base() const;  // the book name the engine names its files saved on the way after (".store", ...)
	void learn_command(int id);
	void start_learning(const std::string &command, JobFiles *files = nullptr);
	// `keeps_book`: the command does not change the book (book deviate ... export)
	void start_learning_at(const std::string &command, const Position &start, const std::string &moves, bool keeps_book = false,
	                       JobFiles *files = nullptr);
	void queue_missing();
	bool engine_aux_conflict(const std::wstring &file, bool book) const;
	bool queued_book_conflict(const std::string &command, int role = 0) const;
	bool prepare_book_commands(const std::string &command, std::string *out, JobFiles *files);
	void next_in_queue();
	void reduce_command();  // the menu: the window of X, Y and the position, then reduce_book
	// book reduce X Y from the initial position or the position shown: the count is asked first (false: not asked)
	bool reduce_book(int x, int y, bool initial, bool ask);
	void reduce_counted();  // the count has come (WM_REDUCE): asked, then the command runs
	void reduce_answer(const Fields &f, bool done);  // the last line of the answer of the count
	// an engine has warned that its eval file is not made for it (newedax.13 with an older eval.dat): the log and the
	// status line each time, a box once (WM_EVAL_WARN: eval_mismatch_box, not while a script runs)
	void eval_mismatch(int role);
	void eval_mismatch_box();
	bool eval_warned_ = false;  // the box has been asked for (once while the app runs)
	int eval_warned_role_ = 0;
	void watch_engines();
	void stop_learning();
	void continue_learning();
	void learning_line(const std::string &line);
	void learning_ended();
	void forget_engine_state(int role);  // after "stop": the position and level sent before are unknown
	void stop_search(int role);  // "stop" to the search engine (1) or the compare engine (4); its lines after are not taken
	void send_hint(const Position &p, bool background);
	int new_id();                     // the number of a request (id=, echo markers): 1 .. kMaxRequestId, again from 1
	void forget_main_requests();
	void discard_book_preview(int id);      // the main engine closed: its requests and the analyses asked of it go
	std::string stop_main_analyses(); // the book analyses in progress stop ("stop id=" lines to send), their answers dropped
	void stop_request(std::string &out, int &id);  // "stop id=<id>" added to `out`, the answer dropped; id becomes 0
	void cancel_reduce(std::string *out);  // the count of book reduce goes (its "stop id=" added to `out` if not null)
	void board_to(int role, std::string &out, const Position &p);  // "setboard" when the engine has another position
	// a request to the main engine at `p`, added to `out`: "<command> id=<n> <args>" after the position; its number,
	// kept in requests_ with `params` (the book settings of Book and Graph)
	int ask_main(std::string &out, const Position &p, Request::Kind kind, const char *command, const std::string &args = {},
	             const std::string &params = {});
	std::string moves_to_cursor() const;  // the moves of the game up to the place shown, for "play" (a pass "pa")
	// the options of an engine without the book (an empty book of its own in the temporary folder); none when the
	// engine could not open that name. `made`: the empty book is written here (else the engine makes it as it starts)
	std::optional<std::wstring> nobook_args(const wchar_t *name, bool made = true) const;
	void compute_line();
	std::string book_params() const;
	std::wstring engine_dir() const { return engine_dir(kind_); }
	std::wstring engine_name() const;
	std::wstring engine_exe() const { return engine_exe(kind_); }  // empty when there is none
	std::wstring engine_eval() const { return engine_eval(kind_); }
	// eval file, threads, level, hash; none (said in the log) when the engine could not open the eval file by its name
	std::optional<std::wstring> engine_args() { return engine_args(kind_); }
	std::wstring engine_dir(EngineKind k) const;
	std::wstring engine_exe(EngineKind k) const;
	std::wstring engine_eval(EngineKind k) const;
	std::optional<std::wstring> engine_args(EngineKind k);
	// the exe and the eval file of the engines of a kind are there (files, not folders); false: the log says which is not
	bool engine_files_ok(EngineKind k, const JobFiles *files = nullptr);
	void send(int role, const std::string &text);

	// ---- app_tools.cpp: the tool engine, the book commands of the menus, the base commands, file dialogs
	bool start_tool(const std::string &commands, const std::wstring &label, JobFiles *files = nullptr);
	void tool_line(const std::string &line);
	void tool_ended(bool stopped);
	void stop_tool();
	void tool_command(int id);
	void base_command(int id);
	bool book_job(int id, std::string *command, std::wstring *warning, JobFiles *files = nullptr);  // the command of a book menu item (false: nothing to do)
	std::wstring pick_open(const wchar_t *filter, const std::wstring &title = {});
	std::wstring pick_save(const wchar_t *filter, const wchar_t *ext, const std::wstring &name, const std::wstring &title = {});
	// a name for the engine (role 0 main, 2 tools); a name the engine cannot take goes through the temporary
	// folder: a file read is copied there, a file written is moved to its place when the job ends
	// (Write, Rewrite, Replace: always written in the temporary folder, and put in the place of the file only when the
	// job has ended well; Rewrite starts from a copy of the file, Replace from no file. Direct: a file the engine itself
	// writes under another name and renames when it is whole, as a book saved, which may be larger than the drive of the
	// temporary folder: given as it is when the engine can open the name, else as Write)
	enum class FileUse { Read, Write, Rewrite, Replace, Direct };
	std::optional<std::string> engine_path_or_say(const std::wstring &path, FileUse use, int role, JobFiles *staged = nullptr);
	std::optional<std::string> replace_path_or_say(const std::wstring &path, int role, JobFiles *staged = nullptr);
	// `ended_well`: the job ended by its end (not stopped, the engine not lost); `job`: 0 for unbound tests, else end_id.
	// Returns false if any pending output file was discarded or could not be moved into place.
	bool finish_moves(int role, bool ended_well = true, int job = 0);
	void cleanup_read_temps(int role);  // removes remaining read-only copies for `role` after its engine has ended
	void commit_job_files(int role, int job, JobFiles &files);
	int write_conflict_role(const std::vector<std::wstring> &targets) const;
	void job_error(int role);  // the job said an error: the files it writes/replaces stay as they are
	std::vector<PendingMove> moves_after_job_;
	std::vector<TempRead> reads_after_job_;
	std::vector<ActiveWrite> active_writes_;
	int temp_files_ = 0;
	void open_log();
	bool save_log(const std::wstring &path) const;

	// ---- app_board.cpp: orientation, board setup, the line of a position, bitboards, images
	void orient_to(int s);
	void begin_edit();
	void end_edit(bool keep);
	void edit_click(int sq, bool right);
	bool edit_key(WPARAM vk);
	void estimate_line();
	void findline_answer(const Fields &f, bool end);
	void send_findline();
	void estimate_without_book(const Position &target);
	void show_found_line(const Game &g, int sym);
	void copy_position(int id);
	void import_position();
	bool take_position_text(const std::string &text);
	void set_position(const Position &p);  // a game from the position (the game before kept), said in the log
	void set_game(const Game &g, bool keep_old);
	void screenshot(const std::wstring &file = {});
	void save_board_image();
	std::wstring images_dir() const;
	bool copy_text(const std::wstring &text);  // false: the clipboard could not be opened or did not take the text
	std::wstring clipboard_text();
	int move_number_at(int sq) const;

	// ---- app_list.cpp: the game list, the search, the kept lines, background jobs
	void run_task(const std::wstring &label, std::function<std::function<void()>(ng::stop_token)> work);
	void task_ended();
	void cancel_task();
	void list_command(int id);
	void list_load(const std::wstring &file, bool add);
	void list_select(int index, bool from_hit = false, int hit = -1);
	void clear_hits();     // the games found by the search of the position are not shown any more
	void clear_list();     // no games in the list, none chosen nor found, and no file it is of
	void list_add_game();  // the game on the board at the end of the list (its moves without the passes)
	void list_search();
	void keep_now(bool quiet = false);
	void kept_command(int id);
	void tree_sync();
	Position tree_position(const std::vector<int> &path) const;
	bool tree_visible(const std::vector<int> &path) const;
	std::optional<Position> tree_next_wanted(bool values = false);
	bool tree_waiting() const;
	void tree_click(const TreeRow &row, bool on_arrow);
	void tree_go(const std::vector<int> &path);
	bool tree_command(const std::vector<std::string> &w, const std::string &rest);
	void load_kept();
	void save_kept();
	void list_from_book();
	void list_book_written(bool add, bool ok, bool empty = false);
	std::wstring book_lines_file(int id) const;  // the file of the book lines asked with request `id` (temporary folder)
	bool ask_book_lines(int loss, int depth, int n, bool add);
	void list_job_script(const std::wstring &label, std::function<void(GameList &)> work);

	// ---- app_play.cpp: games against the computer, the compare mode
	void set_play_mode(PlayMode m, int games = 0);
	void new_play_game(bool keep_old);  // from the start position, the time of each side given again (and its clock)
	bool com_turn() const;
	void com_think();
	void com_timer();
	void com_stop();
	void com_played(int sq);
	void play_line(const std::string &line);
	bool start_play_engine();
	void clock_switch();
	// the time of the side whose clock runs, now: true when it has run out (the game then stops: clock_out); asked
	// before a move is taken, so that a move after the end of the time is not played
	bool clock_ran_out();
	void clock_out(int side);
	void clock_tick();
	void game_end_check();
	void play_command(int id);
	bool take_back();
	EngineKind other_kind() const { return kind_ == EngineKind::Newedax ? EngineKind::Nikque18 : EngineKind::Newedax; }
	void set_compare(bool on);
	void set_decimals(bool on);      // the values of the search with two decimals, or whole
	void send_decimals(int role);    // the setting, to an engine that knows it
	void compare_request();
	void compare_line(const std::string &line);

	// ---- app_script.cpp: the command scripts
	void run_script_file(const std::wstring &file, int depth);
	void pump_script();
	void script_look();      // after the lines of an engine: when all that was asked has come, the script goes on at once
	void schedule_script();  // pump_script later, from the message loop (never inside the reading of an engine's answers)
	void stop_waiting_script(ScriptWait kind);  // stops a script waiting for `kind` when that job failed (said in the log)
	bool script_command(const std::string &line, int depth, std::wstring *error);
	bool script_waiting() const;
	bool script_condition() const;  // what the script waits for has not come (its time not looked at)
};

// drawing (draw_board.cpp, draw_panel.cpp)
void draw_board(App &app);
void draw_cell(App &app, int sq, double t);
void draw_bar(App &app);
void draw_panel(App &app);
void draw_log(App &app);
std::wstring learn_bar_text(const App &app, const std::wstring &elapsed);
// app_play.cpp
bool play_timer(App &app, UINT_PTR id);
std::wstring play_bar_text(const App &app);
// app_tools.cpp (unreachable network share cache)
void reset_unreachable_share_cache();
void set_unreachable_share_clock(std::function<std::chrono::steady_clock::time_point()> clock);
size_t unreachable_share_probe_count();
#ifdef _WIN32
bool volume_supports_acls(const std::wstring &path);
void set_volume_acl_probe(std::function<std::optional<bool>(const std::wstring &)> probe);
#endif

}  // namespace ng
