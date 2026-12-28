#include "platform.h"
#include "gfx.h"

#include "lang.h"

#include <d2d1_1helper.h>
#include <d2d1effects.h>
#include <wincodec.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

namespace ng {

Gfx::~Gfx() { end_frame_wait(); }

bool Gfx::init(NativeWindow hwnd)
{
	hwnd_ = hwnd;
	D2D1_FACTORY_OPTIONS fo{};
	if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
	                             reinterpret_cast<void **>(factory_.GetAddressOf()))))
		return false;
	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
	                               reinterpret_cast<IUnknown **>(dwrite_.GetAddressOf()))))
		return false;

	D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
	                                                              D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
	factory_->CreateStrokeStyle(sp, nullptr, 0, &round_join_);

	// unit shapes
	auto make = [&](ComPtr<ID2D1PathGeometry> &g, const D2D1_POINT_2F *pts, int n) {
		if (FAILED(factory_->CreatePathGeometry(&g))) return false;
		ComPtr<ID2D1GeometrySink> s;
		if (FAILED(g->Open(&s))) return false;
		s->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
		for (int i = 1; i < n; ++i) s->AddLine(pts[i]);
		s->EndFigure(D2D1_FIGURE_END_CLOSED);
		return SUCCEEDED(s->Close());
	};
	const D2D1_POINT_2F spark[] = {{0, -0.5f}, {0.09f, -0.09f}, {0.5f, 0}, {0.09f, 0.09f},
	                               {0, 0.5f},  {-0.09f, 0.09f}, {-0.5f, 0}, {-0.09f, -0.09f}};
	if (!make(sparkle_, spark, 8)) return false;
	D2D1_POINT_2F st[10];
	for (int i = 0; i < 10; ++i) {
		const float a = static_cast<float>(-std::numbers::pi / 2 + i * std::numbers::pi / 5);
		const float r = (i & 1) ? 0.2f : 0.5f;
		st[i] = {r * std::cos(a), r * std::sin(a) + 0.04f};
	}
	if (!make(star_, st, 10)) return false;
	const D2D1_POINT_2F rib[] = {{-0.35f, -0.5f}, {0.35f, -0.5f}, {0.35f, 0.5f}, {0, 0.22f}, {-0.35f, 0.5f}};
	if (!make(ribbon_, rib, 5)) return false;
	{
		if (FAILED(factory_->CreatePathGeometry(&heart_))) return false;
		ComPtr<ID2D1GeometrySink> s;
		if (FAILED(heart_->Open(&s))) return false;
		s->BeginFigure({0, 0.42f}, D2D1_FIGURE_BEGIN_FILLED);
		s->AddBezier({{-0.62f, 0.02f}, {-0.36f, -0.52f}, {0, -0.2f}});
		s->AddBezier({{0.36f, -0.52f}, {0.62f, 0.02f}, {0, 0.42f}});
		s->EndFigure(D2D1_FIGURE_END_CLOSED);
		if (FAILED(s->Close())) return false;
	}
	{
		// a paw: one large pad and four toes
		const D2D1_ELLIPSE parts[] = {
			{{0, 0.17f}, 0.27f, 0.22f},    {{-0.33f, -0.1f}, 0.1f, 0.125f}, {{-0.12f, -0.3f}, 0.105f, 0.13f},
			{{0.12f, -0.3f}, 0.105f, 0.13f}, {{0.33f, -0.1f}, 0.1f, 0.125f},
		};
		ID2D1Geometry *gs[5];
		ComPtr<ID2D1EllipseGeometry> es[5];
		for (int i = 0; i < 5; ++i) {
			if (FAILED(factory_->CreateEllipseGeometry(parts[i], &es[i]))) return false;
			gs[i] = es[i].Get();
		}
		ComPtr<ID2D1GeometryGroup> grp;
		if (FAILED(factory_->CreateGeometryGroup(D2D1_FILL_MODE_WINDING, gs, 5, &grp))) return false;
		paw_ = grp;
	}
	{
		if (FAILED(factory_->CreatePathGeometry(&rays_))) return false;
		ComPtr<ID2D1GeometrySink> s;
		if (FAILED(rays_->Open(&s))) return false;
		for (int i = 0; i < 10; ++i) {
			const double a = i * std::numbers::pi / 5, w = 0.07;
			s->BeginFigure({0, 0}, D2D1_FIGURE_BEGIN_FILLED);
			s->AddLine({static_cast<float>(std::cos(a - w)), static_cast<float>(std::sin(a - w))});
			s->AddLine({static_cast<float>(std::cos(a + w)), static_cast<float>(std::sin(a + w))});
			s->EndFigure(D2D1_FIGURE_END_CLOSED);
		}
		if (FAILED(s->Close())) return false;
	}
	return create_device();
}

// A part that cannot be made (memory, the driver): nothing of the device is kept, and the next frame tries again.
bool Gfx::create_device()
{
	const auto failed = [this] {
		release_device();
		return false;
	};
	const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
	                                    D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
	const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 5, D3D11_SDK_VERSION,
	                               &d3d_, nullptr, nullptr);
	if (FAILED(hr))
		hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 5, D3D11_SDK_VERSION, &d3d_,
		                       nullptr, nullptr);
	if (FAILED(hr)) return failed();
	ComPtr<IDXGIDevice1> dxgi;
	if (FAILED(d3d_.As(&dxgi))) return failed();
	dxgi->SetMaximumFrameLatency(1);
	if (FAILED(factory_->CreateDevice(dxgi.Get(), &device_))) return failed();
	if (FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) return failed();
	dc_.As(&dc1_);
	canvas_.d = dc_.Get();
	canvas_.factory = factory_.Get();
	dc_->SetDpi(96.0f, 96.0f);
	dc_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);

	ComPtr<IDXGIAdapter> adapter;
	if (FAILED(dxgi->GetAdapter(&adapter))) return failed();
	ComPtr<IDXGIFactory2> dxgi_factory;
	if (FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgi_factory)))) return failed();
	if (!create_swap_chain(dxgi_factory.Get())) return failed();
	dxgi_factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
	if (FAILED(dc_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &brush_))) return failed();
	create_target();
	return true;
}

bool Gfx::create_swap_chain(IDXGIFactory2 *factory)
{
	DXGI_SWAP_CHAIN_DESC1 sd{};
	sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.SampleDesc.Count = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.BufferCount = 2;
	sd.Scaling = DXGI_SCALING_NONE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
	sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
	sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
	if (SUCCEEDED(factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &sd, nullptr, nullptr, &swap_))) {
		swap_flags_ = sd.Flags;
		ComPtr<IDXGISwapChain2> swap2;
		if (SUCCEEDED(swap_.As(&swap2)) && SUCCEEDED(swap2->SetMaximumFrameLatency(1))) frame_shown_ = swap2->GetFrameLatencyWaitableObject();
		if (frame_shown_) frame_wait_ = CreateThreadpoolWait(frame_shown, this, nullptr);
		return true;
	}
	sd.Flags = swap_flags_ = 0;  // (a system without them)
	return SUCCEEDED(factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &sd, nullptr, nullptr, &swap_));
}

bool Gfx::frame_ready(unsigned msg)
{
	if (!frame_shown_ || !frame_wait_) return true;
	// (all of the signals: the frame after a change of the size does not wait for one)
	while (WaitForSingleObject(frame_shown_, 0) == WAIT_OBJECT_0) frame_free_ = true;
	if (frame_free_ || full_present_needed_) return true;
	if (!frame_asked_.exchange(true)) {
		frame_msg_ = msg;
		// (a screen that takes no frames for a second, turned off or of a session closed: drawn all the same)
		ULARGE_INTEGER t;
		t.QuadPart = static_cast<ULONGLONG>(-10'000'000LL);
		FILETIME limit{t.LowPart, t.HighPart};
		SetThreadpoolWait(frame_wait_, frame_shown_, &limit);
	}
	return false;
}

void CALLBACK Gfx::frame_shown(PTP_CALLBACK_INSTANCE, void *gfx, PTP_WAIT, TP_WAIT_RESULT)
{
	Gfx *g = static_cast<Gfx *>(gfx);
	const unsigned msg = g->frame_msg_;
	g->frame_free_ = true;
	g->frame_asked_ = false;
	PostMessageW(g->hwnd_, msg, 0, 0);
}

void Gfx::end_frame_wait()
{
	if (frame_wait_) {
		SetThreadpoolWait(frame_wait_, nullptr, nullptr);
		WaitForThreadpoolWaitCallbacks(frame_wait_, TRUE);
		CloseThreadpoolWait(frame_wait_);
		frame_wait_ = nullptr;
	}
	if (frame_shown_) {
		CloseHandle(frame_shown_);
		frame_shown_ = nullptr;
	}
	frame_free_ = false;
	if (frame_asked_.exchange(false)) PostMessageW(hwnd_, frame_msg_, 0, 0);  // (what waits is drawn with the new device)
}

// (not made: target_ stays empty, and begin_frame tries again)
void Gfx::create_target()
{
	ComPtr<IDXGISurface> surface;
	if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return;
	const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
		D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
		D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
	if (FAILED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &target_)) || !target_) {
		target_.Reset();
		return;
	}
	dc_->SetTarget(target_.Get());
	const D2D1_SIZE_U s = target_->GetPixelSize();
	width_ = s.width;
	height_ = s.height;
	full_present_needed_ = true;
}

void Gfx::release_device()
{
	glows_.clear();
	pictures_.clear();
	gradients_.clear();
	shapes_.clear();  // the realizations belong to the device
	brush_.Reset();
	target_.Reset();
	canvas_.d = nullptr;
	dc_.Reset();
	dc1_.Reset();
	device_.Reset();
	end_frame_wait();
	swap_.Reset();
	d3d_.Reset();
}

void Gfx::resize()
{
	if (!swap_) return;
	RECT rc;
	GetClientRect(hwnd_, &rc);
	const UINT w = std::max<LONG>(1, rc.right - rc.left), h = std::max<LONG>(1, rc.bottom - rc.top);
	if (w == width_ && h == height_) return;
	dc_->SetTarget(nullptr);
	target_.Reset();
	if (FAILED(swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, swap_flags_))) {
		release_device();
		create_device();
		return;
	}
	create_target();
}

bool Gfx::begin_frame()
{
	if (!dc_ && !create_device()) return false;
	if (!target_) create_target();
	if (!target_) return false;
	dc_->BeginDraw();
	dc_->SetTransform(D2D1::Matrix3x2F::Identity());
	drawing_ = true;
	return true;
}

void Gfx::end_frame(const std::vector<D2D1_RECT_F> *dirty)
{
	drawing_ = false;
	const HRESULT hr = dc_->EndDraw();
	if (hr == D2DERR_RECREATE_TARGET) {
		release_device();
		return;
	}
	frame_free_ = false;
	HRESULT pr;
	if (dirty && !dirty->empty() && !full_present_needed_) {
		std::vector<RECT> rects;
		rects.reserve(dirty->size());
		for (const auto &r : *dirty) {
			RECT x{static_cast<LONG>(std::floor(r.left)), static_cast<LONG>(std::floor(r.top)),
			       static_cast<LONG>(std::ceil(r.right)), static_cast<LONG>(std::ceil(r.bottom))};
			x.left = std::max<LONG>(0, x.left);
			x.top = std::max<LONG>(0, x.top);
			x.right = std::min<LONG>(width_, x.right);
			x.bottom = std::min<LONG>(height_, x.bottom);
			if (x.right > x.left && x.bottom > x.top) rects.push_back(x);
		}
		DXGI_PRESENT_PARAMETERS pp{static_cast<UINT>(rects.size()), rects.data(), nullptr, nullptr};
		pr = swap_->Present1(1, 0, &pp);
	} else {
		DXGI_PRESENT_PARAMETERS pp{};
		pr = swap_->Present1(1, 0, &pp);
		full_present_needed_ = false;
	}
	if (pr == DXGI_ERROR_DEVICE_REMOVED || pr == DXGI_ERROR_DEVICE_RESET) release_device();
}

ID2D1SolidColorBrush *Gfx::brush(const D2D1_COLOR_F &c)
{
	brush_->SetColor(c);
	brush_->SetOpacity(1.0f);
	return brush_.Get();
}

ID2D1LinearGradientBrush *Gfx::gradient(int id, const D2D1_GRADIENT_STOP *stops, UINT n)
{
	auto it = gradients_.find(id);
	if (it != gradients_.end()) return it->second.Get();
	// (one that cannot be made is null, and not kept: it is made again the next time)
	ComPtr<ID2D1GradientStopCollection> sc;
	if (FAILED(dc_->CreateGradientStopCollection(stops, n, &sc)) || !sc) return nullptr;
	ComPtr<ID2D1LinearGradientBrush> b;
	if (FAILED(dc_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 1}), sc.Get(), &b)) || !b)
		return nullptr;
	return (gradients_[id] = b).Get();
}

IDWriteTextFormat *Gfx::text(float px, bool bold, Align align, Face face)
{
	const std::uint64_t key = static_cast<std::uint64_t>(static_cast<std::uint32_t>(static_cast<int>(px * 4))) << 8 |
	                          static_cast<std::uint64_t>(align) << 2 | (bold ? 2u : 0u) | (face == Face::Number ? 1u : 0u);
	auto it = formats_.find(key);
	if (it != formats_.end()) return it->second.Get();
	// (one that cannot be made, as of a size not over 0, is null and not kept: draw_text and text_width pass it by)
	ComPtr<IDWriteTextFormat> f;
	if (FAILED(dwrite_->CreateTextFormat(face == Face::Number ? L"Segoe UI" : lang::ui_font(), nullptr,
	                                     bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
	                                     DWRITE_FONT_STRETCH_NORMAL, px, lang::locale(), &f)) ||
	    !f)
		return nullptr;
	f->SetTextAlignment(static_cast<DWRITE_TEXT_ALIGNMENT>(align));
	f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
	f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
	return (formats_[key] = f).Get();
}

size_t Gfx::TextHash::operator()(const TextRoom &k) const noexcept
{
	size_t h = std::hash<std::wstring_view>{}(k.text);
	for (const std::uint64_t x : {static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(k.format)),
	                              static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(k.width)) << 32 | std::bit_cast<std::uint32_t>(k.height)}) {
		h ^= x + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
		h *= 0xC2B2AE3D27D4EB4FULL;
	}
	return h ^ (h >> 32);
}

Gfx::TextLaidOut *Gfx::find_text(const TextRoom &k)
{
	if (const auto it = texts_.find(k); it != texts_.end()) return &it->second;
	const auto it = texts_before_.find(k);
	if (it == texts_before_.end()) return nullptr;
	TextLaidOut t = std::move(it->second);
	texts_before_.erase(it);
	return keep_text(k, std::move(t));
}

Gfx::TextLaidOut *Gfx::keep_text(const TextRoom &k, TextLaidOut t)
{
	constexpr size_t kMaxTexts = 512;  // (a frame has about 100)
	if (texts_.size() >= kMaxTexts) {
		texts_before_ = std::move(texts_);
		texts_.clear();
	}
	return &texts_.insert_or_assign(TextKey{std::wstring(k.text), k.format, k.width, k.height}, std::move(t)).first->second;
}

float Gfx::text_width(std::wstring_view s, IDWriteTextFormat *f)
{
	if (!f) return 0;
	const TextRoom room{s, f, 10000.0f, 1000.0f};
	if (const TextLaidOut *t = find_text(room); t && !t->layout) return t->width;
	ComPtr<IDWriteTextLayout> l;
	if (FAILED(dwrite_->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), f, room.width, room.height, &l))) return 0;
	DWRITE_TEXT_METRICS m{};
	l->GetMetrics(&m);
	return keep_text(room, {nullptr, m.widthIncludingTrailingWhitespace})->width;
}

void Gfx::draw_text(std::wstring_view s, IDWriteTextFormat *f, const D2D1_RECT_F &r, const D2D1_COLOR_F &c, bool clip)
{
	if (!f) return;
	const D2D1_DRAW_TEXT_OPTIONS options = clip ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE;
	const TextRoom room{s, f, r.right - r.left, r.bottom - r.top};
	const TextLaidOut *t = find_text(room);
	if (t && !t->layout) t = nullptr;  // (the room of a width measured)
	if (!t && room.width >= 0 && room.height >= 0) {
		ComPtr<IDWriteTextLayout> l;
		if (SUCCEEDED(dwrite_->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), f, room.width, room.height, &l)) && l)
			t = keep_text(room, {l, 0});
	}
	if (t) dc_->DrawTextLayout({r.left, r.top}, t->layout.Get(), brush(c), options);
	else dc_->DrawText(s.data(), static_cast<UINT32>(s.size()), f, r, brush(c), options);
}

void Gfx::draw_picture(const std::wstring &key, const D2D1_RECT_F &r, const std::function<void()> &draw)
{
	if (r.left < 0 || r.top < 0 || r.right > width_ || r.bottom > height_ || r.right <= r.left || r.bottom <= r.top ||
	    r.left != std::floor(r.left) || r.top != std::floor(r.top) || r.right != std::floor(r.right) || r.bottom != std::floor(r.bottom)) {
		draw();
		return;
	}
	const D2D1_RECT_U at{static_cast<UINT32>(r.left), static_cast<UINT32>(r.top), static_cast<UINT32>(r.right), static_cast<UINT32>(r.bottom)};
	// (the place is part of the key: the edges of what is drawn are smoothed by where they are on the pixels)
	const std::wstring k = key + L'|' + std::to_wstring(at.left) + L',' + std::to_wstring(at.top) + L',' + std::to_wstring(at.right) + L',' +
	                       std::to_wstring(at.bottom);
	if (const auto it = pictures_.find(k); it != pictures_.end()) {
		dc_->DrawBitmap(it->second.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
		return;
	}
	// drawn on the frame, then kept as it came out there (one that cannot be kept is drawn again the next time)
	draw();
	ComPtr<ID2D1Image> target;
	ComPtr<ID2D1Bitmap1> frame, b;
	dc_->GetTarget(&target);
	if (!target || FAILED(target.As(&frame))) return;
	if (FAILED(dc_->CreateBitmap({at.right - at.left, at.bottom - at.top}, nullptr, 0,
	                             D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, frame->GetPixelFormat(), 96, 96), &b)))
		return;
	const D2D1_POINT_2U origin{0, 0};
	if (FAILED(dc_->Flush()) || FAILED(b->CopyFromBitmap(&origin, frame.Get(), &at))) return;
	if (pictures_.size() >= 128) pictures_.clear();
	pictures_.emplace(k, b);
}

// (null when it cannot be had, and not kept: had again the next time)
ComPtr<IDWriteFontFace> Gfx::font_face(Face face)
{
	ComPtr<IDWriteFontFace> &slot = face == Face::Number ? number_face_ : ui_face_;
	if (slot) return slot;
	ComPtr<IDWriteFontCollection> fc;
	if (FAILED(dwrite_->GetSystemFontCollection(&fc)) || !fc) return nullptr;
	UINT32 index = 0;
	BOOL exists = FALSE;
	if (FAILED(fc->FindFamilyName(face == Face::Number ? L"Segoe UI" : lang::ui_font(), &index, &exists))) exists = FALSE;
	if (!exists && FAILED(fc->FindFamilyName(L"Segoe UI", &index, &exists))) exists = FALSE;
	if (!exists) index = 0;
	ComPtr<IDWriteFontFamily> fam;
	ComPtr<IDWriteFont> font;
	ComPtr<IDWriteFontFace> ff;
	if (index >= fc->GetFontFamilyCount() || FAILED(fc->GetFontFamily(index, &fam)) || !fam ||
	    FAILED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) ||
	    !font || FAILED(font->CreateFontFace(&ff)) || !ff)
		return nullptr;
	return slot = ff;
}

std::wstring Gfx::shape_key(std::wstring_view text, float em, Face face) const
{
	return std::wstring(text) + L'|' + std::to_wstring(static_cast<int>(em * 2)) + (face == Face::Number ? L"N" : L"U");
}

const NumberShape &Gfx::shape(std::wstring_view text, float em, Face face)
{
	const std::wstring key = shape_key(text, em, face);
	auto it = shapes_.find(key);
	if (it != shapes_.end()) return it->second;

	// (without the font or the geometry: a shape of nothing, not kept, which is drawn as nothing)
	static const NumberShape kNone{};
	ComPtr<IDWriteFontFace> ff = font_face(face);
	if (!ff) return kNone;
	std::vector<UINT32> cps;
	for (size_t i = 0; i < text.size(); ++i) {
		UINT32 c = text[i];
		if (c >= 0xd800 && c < 0xdc00 && i + 1 < text.size()) c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
		cps.push_back(c);
	}
	std::vector<UINT16> glyphs(cps.size());
	ff->GetGlyphIndices(cps.data(), static_cast<UINT32>(cps.size()), glyphs.data());
	if (face == Face::Number) {
		for (UINT16 g : glyphs)
			if (g == 0) {  // not in the number font: the UI font
				if (ComPtr<IDWriteFontFace> ui = font_face(Face::Ui)) {
					ff = ui;
					ff->GetGlyphIndices(cps.data(), static_cast<UINT32>(cps.size()), glyphs.data());
				}
				break;
			}
	}
	DWRITE_FONT_METRICS fm;
	ff->GetMetrics(&fm);
	std::vector<DWRITE_GLYPH_METRICS> gm(glyphs.size());
	ff->GetDesignGlyphMetrics(glyphs.data(), static_cast<UINT32>(glyphs.size()), gm.data());
	std::vector<float> adv(glyphs.size());
	for (size_t i = 0; i < glyphs.size(); ++i) adv[i] = gm[i].advanceWidth * em / fm.designUnitsPerEm;

	NumberShape s;
	ComPtr<ID2D1GeometrySink> sink;
	if (FAILED(factory_->CreatePathGeometry(&s.geom)) || !s.geom || FAILED(s.geom->Open(&sink)) || !sink) return kNone;
	sink->SetFillMode(D2D1_FILL_MODE_WINDING);
	ff->GetGlyphRunOutline(em, glyphs.data(), adv.data(), nullptr, static_cast<UINT32>(glyphs.size()), FALSE, FALSE,
	                       sink.Get());
	sink->Close();
	s.geom->GetBounds(nullptr, &s.bounds);
	if (shapes_.size() > 2048) shapes_.clear();
	return shapes_[key] = std::move(s);
}

// Whether the glows kept, with one more of `pixels` pixels, are too many: more than 512, or more than kGlowPixels pixels
// in all (a large window has large ones). They are then all made again as they are drawn.
constexpr double kGlowPixels = 32.0 * 1024 * 1024;

static bool glows_too_many(const std::unordered_map<std::wstring, Glow> &glows, double pixels)
{
	if (glows.size() > 512) return true;
	for (const auto &[k, g] : glows) {
		const D2D1_SIZE_U s = g.bitmap->GetPixelSize();
		pixels += static_cast<double>(s.width) * s.height;
	}
	return pixels > kGlowPixels;
}

static std::wstring glow_key(std::wstring_view shape_key, const D2D1_COLOR_F &c, float radius)
{
	wchar_t b[96];
	swprintf(b, 96, L"|%02x%02x%02x%02x|%d", static_cast<int>(c.r * 255), static_cast<int>(c.g * 255),
	         static_cast<int>(c.b * 255), static_cast<int>(c.a * 255), static_cast<int>(radius * 4));
	return std::wstring(shape_key) + b;
}

void Gfx::prepare_glow(std::wstring_view text, float em, const D2D1_COLOR_F &color, float radius, Face face)
{
	if (!dc_ || drawing_) return;
	const std::wstring key = glow_key(shape_key(text, em, face), color, radius);
	if (glows_.count(key)) return;
	const NumberShape &s = shape(text, em, face);
	if (!s.geom) return;  // (no outline: no glow)
	const float pad = std::ceil(radius * 3.0f) + 2.0f;
	const D2D1_SIZE_U size{static_cast<UINT32>(std::ceil(s.bounds.right - s.bounds.left + 2 * pad)),
	                       static_cast<UINT32>(std::ceil(s.bounds.bottom - s.bounds.top + 2 * pad))};
	if (size.width == 0 || size.height == 0 || size.width > 4096 || size.height > 4096) return;
	const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
		D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
	ComPtr<ID2D1Bitmap1> mask, out;
	if (FAILED(dc_->CreateBitmap(size, nullptr, 0, bp, &mask)) || FAILED(dc_->CreateBitmap(size, nullptr, 0, bp, &out)))
		return;
	ComPtr<ID2D1Image> old;
	dc_->GetTarget(&old);
	const D2D1_POINT_2F origin{pad - s.bounds.left, pad - s.bounds.top};

	dc_->SetTarget(mask.Get());
	dc_->BeginDraw();
	dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
	dc_->SetTransform(D2D1::Matrix3x2F::Translation(origin.x, origin.y));
	dc_->FillGeometry(s.geom.Get(), brush(D2D1::ColorF(1, 1, 1, 1)));
	dc_->EndDraw();

	ComPtr<ID2D1Effect> shadow;
	if (FAILED(dc_->CreateEffect(CLSID_D2D1Shadow, &shadow)) || !shadow) {
		dc_->SetTarget(old.Get());
		return;  // (not kept: made again the next time)
	}
	shadow->SetInput(0, mask.Get());
	shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, radius);
	shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(color.r, color.g, color.b, color.a));
	dc_->SetTarget(out.Get());
	dc_->BeginDraw();
	dc_->SetTransform(D2D1::Matrix3x2F::Identity());
	dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
	dc_->DrawImage(shadow.Get());
	dc_->EndDraw();

	dc_->SetTarget(old.Get());
	if (glows_too_many(glows_, static_cast<double>(size.width) * size.height)) glows_.clear();
	glows_[key] = Glow{out, {-origin.x, -origin.y}};
}

const Glow *Gfx::glow(std::wstring_view text, float em, const D2D1_COLOR_F &color, float radius, Face face) const
{
	auto it = glows_.find(glow_key(shape_key(text, em, face), color, radius));
	return it == glows_.end() ? nullptr : &it->second;
}

void Gfx::clear_shapes()
{
	shapes_.clear();
	glows_.clear();
}

void Gfx::clear_fonts()
{
	formats_.clear();
	texts_.clear();
	texts_before_.clear();
	ui_face_.Reset();
	clear_shapes();
}

// the realizations are made for scales up to 1.1 (the pulse of the stages 6 and 7)
static float tolerance()
{
	return D2D1::ComputeFlatteningTolerance(D2D1::Matrix3x2F::Identity(), 96.0f, 96.0f, 1.1f);
}

void Gfx::fill_shape(const NumberShape &s, ID2D1Brush *b)
{
	if (!s.geom) return;
	if (dc1_ && !s.fill_real) dc1_->CreateFilledGeometryRealization(s.geom.Get(), tolerance(), &s.fill_real);
	if (s.fill_real) dc1_->DrawGeometryRealization(s.fill_real.Get(), b);
	else dc_->FillGeometry(s.geom.Get(), b);
}

void Gfx::stroke_shape(const NumberShape &s, ID2D1Brush *b, float stroke_w)
{
	if (!s.geom) return;
	if (dc1_ && (!s.stroke_real || s.stroke_w != stroke_w)) {
		s.stroke_real.Reset();
		dc1_->CreateStrokedGeometryRealization(s.geom.Get(), tolerance(), stroke_w, round_join_.Get(), &s.stroke_real);
		s.stroke_w = stroke_w;
	}
	if (s.stroke_real) dc1_->DrawGeometryRealization(s.stroke_real.Get(), b);
	else dc_->DrawGeometry(s.geom.Get(), b, stroke_w, round_join_.Get());
}

bool Gfx::save_png(const std::wstring &path, const D2D1_RECT_U &crop, const std::function<void()> &draw)
{
	if (!WriteGuard::allows(path)) return false;
	if (!dc_ || drawing_ || width_ == 0 || height_ == 0) return false;
	if (crop.right <= crop.left || crop.bottom <= crop.top || crop.right > width_ || crop.bottom > height_) return false;
	const D2D1_PIXEL_FORMAT pf = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
	ComPtr<ID2D1Bitmap1> frame, read;
	if (FAILED(dc_->CreateBitmap({width_, height_}, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pf, 96, 96), &frame)))
		return false;
	ComPtr<ID2D1Image> old;
	dc_->GetTarget(&old);
	dc_->SetTarget(frame.Get());
	dc_->BeginDraw();
	dc_->SetTransform(D2D1::Matrix3x2F::Identity());
	drawing_ = true;
	draw();
	drawing_ = false;
	const HRESULT hr = dc_->EndDraw();
	dc_->SetTarget(old.Get());
	if (FAILED(hr)) return false;
	const D2D1_SIZE_U size{crop.right - crop.left, crop.bottom - crop.top};
	if (FAILED(dc_->CreateBitmap(size, nullptr, 0,
	                             D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf, 96, 96),
	                             &read)))
		return false;
	const D2D1_POINT_2U at{0, 0};
	if (FAILED(read->CopyFromBitmap(&at, frame.Get(), &crop))) return false;
	D2D1_MAPPED_RECT mr{};
	if (FAILED(read->Map(D2D1_MAP_OPTIONS_READ, &mr))) return false;
	// the frame is opaque: every alpha 255
	std::vector<BYTE> px(static_cast<size_t>(size.width) * 4 * size.height);
	for (UINT y = 0; y < size.height; ++y) {
		const BYTE *src = mr.bits + static_cast<size_t>(y) * mr.pitch;
		BYTE *dst = px.data() + static_cast<size_t>(y) * size.width * 4;
		std::memcpy(dst, src, static_cast<size_t>(size.width) * 4);
		for (UINT x = 0; x < size.width; ++x) dst[x * 4 + 3] = 255;
	}
	read->Unmap();

	ComPtr<IWICImagingFactory> wic;
	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapEncoder> enc;
	ComPtr<IWICBitmapFrameEncode> fe;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
	if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
	if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
	    FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(enc->CreateNewFrame(&fe, nullptr)) ||
	    FAILED(fe->Initialize(nullptr)) || FAILED(fe->SetSize(size.width, size.height)))
		return false;
	WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
	if (FAILED(fe->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) return false;
	if (FAILED(fe->WritePixels(size.height, size.width * 4, static_cast<UINT>(px.size()), px.data()))) return false;
	return SUCCEEDED(fe->Commit()) && SUCCEEDED(enc->Commit());
}

}  // namespace ng
