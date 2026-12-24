// BrowserDownloadsView - arayüz. Sadece Windows'un kendi parçaları: Direct2D (çizim), DirectWrite (yazı), WIC (simgeler).
// Sürekli kare çizmez: yalnızca bir şey değişince (fare, tuş, tarama ilerlemesi) yeniden çizer.
#include "app.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <ntsecapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unordered_map>

static std::string U8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
// Arama için küçük harf: Windows'un kendi çevirisi, "Ş/ş", "Ü/ü" gibi harfleri de kapsar
static std::string LowerU8(std::wstring s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return U8(s); }
static ULONGLONG NowFt() { FILETIME f; GetSystemTimeAsFileTime(&f); return (ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime; }

// Son etkileşimli kullanıcı girişinin zamanı; bulunamazsa açılış zamanı
static ULONGLONG LastLogon() {
    ULONGLONG boot = NowFt() - GetTickCount64() * 10000ULL, best = 0;
    ULONG n; PLUID ls;
    if (LsaEnumerateLogonSessions(&n, &ls) != 0) return boot;
    for (ULONG i = 0; i < n; i++) {
        PSECURITY_LOGON_SESSION_DATA d = nullptr;
        if (LsaGetLogonSessionData(&ls[i], &d) != 0 || !d) continue;
        std::wstring dom(d->LogonDomain.Buffer ? d->LogonDomain.Buffer : L"", d->LogonDomain.Length / 2);
        bool human = d->LogonType == Interactive || d->LogonType == RemoteInteractive || d->LogonType == CachedInteractive;
        if (human && dom != L"Window Manager" && dom != L"Font Driver Host") best = std::max(best, (ULONGLONG)d->LogonTime.QuadPart);
        LsaFreeReturnBuffer(d);
    }
    LsaFreeReturnBuffer(ls);
    return best ? best : boot;
}

// ---------------- Tarama (arka plan) ----------------
static std::mutex g_mx;                    // g_items'ı korur
static std::vector<Item> g_items;
static std::atomic<unsigned> g_ver{ 0 };
static std::atomic<bool> g_running{ false };
static std::atomic<int> g_phase{ 0 };      // 0 okunuyor, 2 bitti
static ULONGLONG g_logon;
static HWND g_hwnd;
enum { TIMER_SCAN = 1, TIMER_TIP = 2, TIMER_ICONS = 3 };

static void ScanThread() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   // SS sırasında oyuncunun PC'sini kasmasın
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    g_logon = LastLogon();
    std::vector<Item> items = LoadAll();
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.startFt > b.startFt; });
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_items = std::move(items); g_ver++;
    }
    CoUninitialize();
    g_phase = 2; g_ver++;
    g_running = false;
}
static void StartScan() {
    if (g_running.exchange(true)) return;
    g_phase = 0;
    std::thread(ScanThread).detach();
    SetTimer(g_hwnd, TIMER_SCAN, 100, nullptr);   // tarama sürerken saniyede en fazla 10 kez yenile
}

// ---------------- Renkler (Q mavisi) ----------------
static D2D1_COLOR_F Rgb(float r, float g, float b, float a = 1) { return { r, g, b, a }; }
static const D2D1_COLOR_F C_BG = Rgb(0.055f, 0.063f, 0.078f), C_PANEL = Rgb(0.078f, 0.090f, 0.114f), C_LINE = Rgb(0.137f, 0.157f, 0.200f),
                          C_TEXT = Rgb(0.90f, 0.91f, 0.94f), C_DIM = Rgb(0.56f, 0.59f, 0.66f), C_ACCENT = Rgb(0.29f, 0.51f, 1.0f),
                          C_RED = Rgb(0.94f, 0.32f, 0.37f), C_GREEN = Rgb(0.24f, 0.84f, 0.55f), C_AMBER = Rgb(0.96f, 0.65f, 0.14f),
                          C_HOVER = Rgb(0.11f, 0.125f, 0.16f), C_ROW_RED = Rgb(0.35f, 0.14f, 0.14f), C_ROW_SEL = Rgb(0.13f, 0.23f, 0.44f);
static D2D1_COLOR_F Alpha(D2D1_COLOR_F c, float a) { c.a = a; return c; }

// ---------------- UI'nin kendi kopyası (çizerken kilit yok) ----------------
struct Row {
    Item it;
    D2D1_COLOR_F col[NC];
    std::wstring key;
    std::string hay;   // aramak için küçük harf
    bool red, boot;
};
static std::vector<Row> g_rows;
static int g_cExe, g_cArc, g_cDel, g_cDisk, g_cNoHist, g_cBoot;

static Row MakeRow(const Item& src) {
    Row r;
    r.it = src;
    Item& it = r.it;
    bool del = it.exists == 0;
    // silinmiş exe / arşiv: kırmızı satır (silinmiş video, resim vb. kırmızı olmaz)
    r.red = del && (it.exe || it.archive);
    r.boot = it.startFt && (ULONGLONG)it.startFt >= g_logon;
    for (auto& c : r.col) c = del ? C_DIM : C_TEXT;
    r.col[C_FILE] = r.red ? C_RED : del ? C_DIM : C_TEXT;
    r.col[C_START] = r.col[C_BROWSER] = C_DIM;
    r.col[C_STATUS] = it.exists == 1 ? C_GREEN : del ? C_RED : C_DIM;
    r.col[C_STATE] = it.t[C_STATE] == L"Complete" ? C_TEXT : it.t[C_STATE] == L"-" ? C_DIM : C_AMBER;
    r.key = it.t[C_PATH] + L"|" + it.t[C_START] + L"|" + it.t[C_URL] + L"|" + it.t[C_BROWSER] + L"|" + it.t[C_PROFILE] + L"|" + it.t[C_USER];
    std::wstring h;
    for (int c = 0; c < NT; c++) { h += it.t[c]; h += L'|'; }
    r.hay = LowerU8(h + it.chain + L"|" + it.referrer);
    return r;
}
static bool SyncRows() {   // veri değiştiyse kopyayı yenile
    static unsigned seen = ~0u;
    unsigned v = g_ver;
    if (v == seen) return false;
    std::lock_guard<std::mutex> lk(g_mx);
    seen = g_ver;
    g_rows.clear();
    g_cExe = g_cArc = g_cDel = g_cDisk = g_cNoHist = g_cBoot = 0;
    for (auto& e : g_items) {
        g_rows.push_back(MakeRow(e));
        auto& r = g_rows.back();
        g_cExe += r.it.exe; g_cArc += r.it.archive;
        g_cDel += r.it.exists == 0; g_cDisk += r.it.exists == 1;
        g_cNoHist += r.it.source != SRC_HISTORY; g_cBoot += r.boot;
    }
    wchar_t title[80];
    swprintf(title, 80, L"BrowserDownloadsView - %d downloads", (int)g_rows.size());
    SetWindowTextW(g_hwnd, title);
    return true;
}

// ---------------- Filtre + sıralama ----------------
struct Filters { bool exe, archive, deleted, onDisk, noHistory, sinceLogon; };
static Filters g_filter;
static std::string g_query;
static int g_sortCol = C_START;    // varsayılan: indirme zamanı, yeniden eskiye
static bool g_asc = false;
static std::vector<int> g_vis;
static std::wstring g_sel;         // seçili satırın anahtarı (sıra no Refresh sonrası kayıyor)

static bool Pass(const Row& r) {
    const Item& it = r.it;
    const Filters& f = g_filter;
    // Executables / Archives birlikte seçilirse ikisinden biri yeterli; diğer filtreler birbirini daraltır
    if ((f.exe || f.archive) && !((f.exe && it.exe) || (f.archive && it.archive))) return false;
    if (f.deleted && it.exists != 0) return false;
    if (f.onDisk && it.exists != 1) return false;
    if (f.noHistory && it.source == SRC_HISTORY) return false;
    if (f.sinceLogon && !r.boot) return false;
    return g_query.empty() || r.hay.find(g_query) != std::string::npos;
}
static void SortRows() {
    auto cmp = [](const Row& a, const Row& b) -> int {
        auto num = [](int64_t x, int64_t y) { return x < y ? -1 : x > y; };
        switch (g_sortCol) {
        case C_START: return num(a.it.startFt, b.it.startFt);
        case C_STATUS: return num(a.it.exists, b.it.exists);
        default: return _wcsicmp(a.it.t[g_sortCol].c_str(), b.it.t[g_sortCol].c_str());
        }
    };
    std::stable_sort(g_vis.begin(), g_vis.end(), [&](int x, int y) { int c = cmp(g_rows[x], g_rows[y]); return g_asc ? c < 0 : c > 0; });
}
static void Refilter() {
    g_vis.clear();
    for (int i = 0; i < (int)g_rows.size(); i++) if (Pass(g_rows[i])) g_vis.push_back(i);
    SortRows();
}

// ---------------- Direct2D / DirectWrite ----------------
static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dw;
static IWICImagingFactory* g_wic;
static ID2D1HwndRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_br;
static IDWriteTextFormat *g_fText, *g_fTitle, *g_fSmall;
static float g_scale = 1;   // ekran ölçeği (%150 = 1.5); çizim DIP biriminde, fare pikselde gelir
static HWND g_edit;
static HFONT g_editFont;
static HBRUSH g_editBrush;

template <class T> static void Release(T*& p) { if (p) { p->Release(); p = nullptr; } }

static IDWriteTextFormat* MakeFormat(const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size) {
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    IDWriteInlineObject* dots = nullptr;   // sığmayan yazı "..." ile biter
    g_dw->CreateEllipsisTrimmingSign(f, &dots);
    DWRITE_TRIMMING tr{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
    f->SetTrimming(&tr, dots);
    if (dots) dots->Release();
    return f;
}
static float TextW(IDWriteTextFormat* f, const std::wstring& s) {
    IDWriteTextLayout* l = nullptr;
    float w = 0;
    if (SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 10000, 100, &l))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(l->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
        l->Release();
    }
    return w;
}

// Simgeler: HICON -> WIC -> Direct2D bitmap (çizim hedefi yenilenirse önbellek boşaltılır)
static std::unordered_map<std::wstring, ID2D1Bitmap*> g_icons;
static ID2D1Bitmap* g_logo;
static int g_iconBudget;   // tek çizimde yüklenecek simge sayısı (takılmasın diye)
static bool g_iconsPending;
static ID2D1Bitmap* IconBitmap(HICON h) {
    if (!h || !g_rt) return nullptr;
    IWICBitmap* wb = nullptr;
    IWICFormatConverter* cv = nullptr;
    ID2D1Bitmap* bmp = nullptr;
    if (SUCCEEDED(g_wic->CreateBitmapFromHICON(h, &wb)) && SUCCEEDED(g_wic->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(wb, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)))
        g_rt->CreateBitmapFromWicBitmap(cv, nullptr, &bmp);
    Release(cv);
    Release(wb);
    return bmp;
}
static ID2D1Bitmap* FileIcon(const Row& r) {
    bool exists = r.it.exists == 1;
    const std::wstring& name = r.it.t[C_FILE];
    size_t dot = name.rfind(L'.');
    std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
    // dosya duruyorsa kendi simgesi; yoksa uzantının genel simgesi
    std::wstring key = exists ? r.it.t[C_PATH] : L"*" + ext;
    auto f = g_icons.find(key);
    if (f != g_icons.end()) return f->second;
    if (g_iconBudget <= 0) { g_iconsPending = true; return nullptr; }
    g_iconBudget--;
    SHFILEINFOW fi{};
    if (exists) SHGetFileInfoW(key.c_str(), 0, &fi, sizeof(fi), SHGFI_ICON | SHGFI_LARGEICON);
    if (!fi.hIcon) SHGetFileInfoW(ext.empty() ? L".bin" : ext.c_str(), FILE_ATTRIBUTE_NORMAL, &fi, sizeof(fi), SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES);
    ID2D1Bitmap* b = IconBitmap(fi.hIcon);
    if (fi.hIcon) DestroyIcon(fi.hIcon);
    return g_icons[key] = b;
}
static void DropDeviceResources() {
    for (auto& kv : g_icons) Release(kv.second);
    g_icons.clear();
    Release(g_logo);
    Release(g_br);
    Release(g_rt);
}
static bool EnsureTarget() {
    if (g_rt) return true;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96 * g_scale, 96 * g_scale);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt))) return false;
    g_rt->CreateSolidColorBrush(C_TEXT, &g_br);
    HICON li = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
    g_logo = IconBitmap(li);
    if (li) DestroyIcon(li);
    return true;
}

// ---------------- Çizim yardımcıları ----------------
static D2D1_RECT_F R(float x, float y, float w, float h) { return { x, y, x + w, y + h }; }
static bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static void Fill(const D2D1_RECT_F& r, D2D1_COLOR_F c) { g_br->SetColor(c); g_rt->FillRectangle(r, g_br); }
static void FillRound(const D2D1_RECT_F& r, float rad, D2D1_COLOR_F c) { g_br->SetColor(c); g_rt->FillRoundedRectangle({ r, rad, rad }, g_br); }
static void StrokeRound(const D2D1_RECT_F& r, float rad, D2D1_COLOR_F c) {
    g_br->SetColor(c);
    g_rt->DrawRoundedRectangle({ { r.left + .5f, r.top + .5f, r.right - .5f, r.bottom - .5f }, rad, rad }, g_br, 1);
}
static void Text(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    g_br->SetColor(c);
    g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, r, g_br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}
static void TextCenter(const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, D2D1_COLOR_F c) {
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    Text(s, f, r, c);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

// ---------------- Yerleşim (çizim ve fare aynı hesabı kullanır) ----------------
static const float kBarH = 44, kPad = 12, kRowH = 20, kHeadH = 24, kScrollW = 10, kFooterH = 24, kCtlH = 28, kMenuH = 26;
static float g_colW[NC] = { 300, 140, 76, 96, 80, 440, 380 };
static bool g_colOff[NC];   // sağ tıkla gizlenen sütunlar
static const wchar_t* kColName[NC] = { L"File", L"Downloaded", L"Status", L"State", L"Browser", L"Download URL", L"Web page" };
static float g_scrollY, g_scrollX;

struct Pill { const wchar_t* label; bool* on; int* count; D2D1_COLOR_F col; const wchar_t* tip; };
enum { NPILL = 6 };
static Pill g_pills[NPILL] = {
    { L"Executables", &g_filter.exe, &g_cExe, C_ACCENT, L"exe, dll, sys, msi, bat, ps1, jar, ahk, lua..." },
    { L"Archives", &g_filter.archive, &g_cArc, C_ACCENT, L"zip, rar, 7z, iso..." },
    { L"Deleted", &g_filter.deleted, &g_cDel, C_RED, L"File is no longer at its path: deleted, moved, renamed\nor on a drive that is not connected now." },
    { L"On disk", &g_filter.onDisk, &g_cDisk, C_GREEN, L"File still exists at its path on this PC." },
    { L"No history", &g_filter.noHistory, &g_cNoHist, C_AMBER, L"Not in the browser's download list any more:\nrecovered from deleted history, or a file in Downloads / Desktop\nthat Windows marked as downloaded (Zone.Identifier)." },
    { L"Since logon", &g_filter.sinceLogon, &g_cBoot, C_ACCENT, L"Downloaded since the user's last logon." },
};
static std::wstring PillText(int i) { wchar_t t[64]; swprintf(t, 64, L"%ls  %d", g_pills[i].label, *g_pills[i].count); return t; }

enum { BTN_REFRESH, NBTN };
static std::wstring BtnText(int) { return g_running ? L"Scanning..." : L"Refresh"; }

struct Layout {
    float W, H;
    D2D1_RECT_F btn[NBTN], search, pill[NPILL], table, head, body, vbar, hbar, nors;
    float contentW, contentH;
    bool needV, needH;
};
static float ColW(int c) { return g_colOff[c] ? 0 : g_colW[c]; }
static float ColX(int c) { float x = 0; for (int i = 0; i < c; i++) x += ColW(i); return x; }
static Layout Lay() {
    Layout L{};
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    L.W = rc.right / g_scale; L.H = rc.bottom / g_scale;
    // tek üst çubuk: logo + başlık | arama | filtreler | ... | Refresh
    float cy = (kBarH - kCtlH) / 2, right = L.W - kPad;
    for (int b = 0; b < NBTN; b++) {
        float w = TextW(g_fText, BtnText(b)) + 32;
        L.btn[b] = R(right - w, cy, w, kCtlH);
        right -= w + 8;
    }
    float x = kPad + 30 + TextW(g_fTitle, L"BrowserDownloadsView") + 22;
    L.search = R(x, cy, 300, kCtlH);
    x = L.search.right + 12;
    for (int i = 0; i < NPILL; i++) {
        float w = TextW(g_fText, PillText(i)) + 24;
        L.pill[i] = R(x, cy, w, kCtlH);
        x += w + 6;
    }
    L.table = { kPad, kBarH + 8, L.W - kPad, L.H - kFooterH - 6 };
    L.contentW = ColX(NC);
    L.contentH = g_vis.size() * kRowH;
    float bodyH = L.table.bottom - L.table.top - kHeadH, bodyW = L.table.right - L.table.left;
    L.needH = L.contentW > bodyW;
    if (L.needH) bodyH -= kScrollW;
    L.needV = L.contentH > bodyH;
    if (L.needV) { bodyW -= kScrollW; if (!L.needH && L.contentW > bodyW) { L.needH = true; bodyH -= kScrollW; } }
    L.head = R(L.table.left, L.table.top, bodyW, kHeadH);
    L.body = R(L.table.left, L.table.top + kHeadH, bodyW, std::max(0.f, bodyH));
    L.vbar = R(L.body.right, L.body.top, kScrollW, L.body.bottom - L.body.top);
    L.hbar = R(L.body.left, L.body.bottom, bodyW, kScrollW);
    g_scrollY = std::clamp(g_scrollY, 0.f, std::max(0.f, L.contentH - (L.body.bottom - L.body.top)));
    g_scrollX = std::clamp(g_scrollX, 0.f, std::max(0.f, L.contentW - bodyW));
    float wm = TextW(g_fText, L"Nors");   // sağ alt: "made by Nors" (tıklanan kısım sadece "Nors")
    L.nors = R(L.W - kPad - wm, L.H - kFooterH, wm, kFooterH);
    return L;
}

// ---------------- Fare / etkileşim durumu ----------------
enum Kind { K_NONE, K_BTN, K_PILL, K_HEAD, K_HDIV, K_ROW, K_NORS, K_VTHUMB, K_HTHUMB, K_VTRACK, K_HTRACK, K_MENU };
struct HitT { Kind k = K_NONE; int i = -1; bool operator==(const HitT& o) const { return k == o.k && i == o.i; } };
static HitT g_hover, g_press;
static float g_mx_, g_my_;         // fare (DIP)
static bool g_tip;                 // gecikmeli ipucu açık mı
static float g_dragStart, g_dragOrig;
// Sağ tık menüsü: satır menüsü (kopyala / konumu aç) ya da başlık menüsü (sütun gizle/göster)
static bool g_menu, g_menuHead;
static D2D1_RECT_F g_menuRect;
static std::vector<std::wstring> g_menuItems;
static std::vector<int> g_menuAct;
enum { ACT_NAME, ACT_PATH, ACT_URL, ACT_PAGE, ACT_LOCATE };

static D2D1_RECT_F ThumbV(const Layout& L) {
    float vh = L.body.bottom - L.body.top, th = std::max(24.f, vh * vh / std::max(L.contentH, 1.f));
    float y = L.body.top + (vh - th) * (g_scrollY / std::max(1.f, L.contentH - vh));
    return R(L.vbar.left + 2, y, kScrollW - 4, th);
}
static D2D1_RECT_F ThumbH(const Layout& L) {
    float vw = L.hbar.right - L.hbar.left, tw = std::max(24.f, vw * vw / std::max(L.contentW, 1.f));
    float x = L.hbar.left + (vw - tw) * (g_scrollX / std::max(1.f, L.contentW - vw));
    return R(x, L.hbar.top + 2, tw, kScrollW - 4);
}

static HitT HitTest(const Layout& L, float x, float y) {
    if (g_menu) {
        if (!In(g_menuRect, x, y)) return {};
        int i = int((y - g_menuRect.top - 4) / kMenuH);
        return (i >= 0 && i < (int)g_menuItems.size()) ? HitT{ K_MENU, i } : HitT{};
    }
    for (int b = 0; b < NBTN; b++) if (In(L.btn[b], x, y)) return { K_BTN, b };
    for (int i = 0; i < NPILL; i++) if (In(L.pill[i], x, y)) return { K_PILL, i };
    if (In(L.nors, x, y)) return { K_NORS, 0 };
    if (L.needV) { if (In(ThumbV(L), x, y)) return { K_VTHUMB, 0 }; if (In(L.vbar, x, y)) return { K_VTRACK, 0 }; }
    if (L.needH) { if (In(ThumbH(L), x, y)) return { K_HTHUMB, 0 }; if (In(L.hbar, x, y)) return { K_HTRACK, 0 }; }
    if (In(L.head, x, y)) {
        float cx = x - L.head.left + g_scrollX;
        for (int c = 0; c < NC; c++) {
            if (g_colOff[c]) continue;
            float edge = ColX(c + 1);
            if (std::fabs(cx - edge) <= 4) return { K_HDIV, c };
            if (cx < edge) return { K_HEAD, c };
        }
        return { K_HEAD, -1 };   // boş başlık alanı (sağ tık menüsü için)
    }
    if (In(L.body, x, y)) {
        int k = int((y - L.body.top + g_scrollY) / kRowH);
        if (k >= 0 && k < (int)g_vis.size() && x - L.body.left + g_scrollX < L.contentW) return { K_ROW, k };
    }
    return {};
}

static void EnsureVisible(int k) {
    Layout L = Lay();
    float vh = L.body.bottom - L.body.top, top = k * kRowH;
    if (top < g_scrollY) g_scrollY = top;
    else if (top + kRowH > g_scrollY + vh) g_scrollY = top + kRowH - vh;
}
static int SelIndex() { for (int k = 0; k < (int)g_vis.size(); k++) if (g_rows[g_vis[k]].key == g_sel) return k; return -1; }

static void CopyText(const std::wstring& s) {
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (SetClipboardData(CF_UNICODETEXT, h)) h = nullptr;   // pano artık sahibi
        }
        if (h) GlobalFree(h);
    }
    CloseClipboard();
}

// Fare hangi sütunun üstünde (ipucu için)
static int ColAt(const Layout& L, float x) {
    float cx = x - L.body.left + g_scrollX;
    for (int c = 0; c < NC; c++) if (!g_colOff[c] && cx >= ColX(c) && cx < ColX(c + 1)) return c;
    return -1;
}

// ---------------- Çizim ----------------
static void Paint() {
    if (!EnsureTarget()) return;
    Layout L = Lay();
    g_iconBudget = 8; g_iconsPending = false;
    int ph = g_phase;
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(C_BG);

    // --- Üst çubuk ---
    Fill(R(0, 0, L.W, kBarH), C_PANEL);
    Fill(R(0, kBarH, L.W, 1), C_LINE);
    if (g_logo) g_rt->DrawBitmap(g_logo, R(kPad, (kBarH - 22) / 2, 22, 22));
    Text(L"BrowserDownloadsView", g_fTitle, R(kPad + 30, 0, 300, kBarH), C_TEXT);
    for (int b = 0; b < NBTN; b++) {
        bool hv = g_hover.k == K_BTN && g_hover.i == b, pr = g_press.k == K_BTN && g_press.i == b && hv;
        D2D1_COLOR_F c = g_running ? Alpha(C_ACCENT, 0.5f) : pr ? Rgb(0.22f, 0.43f, 0.92f) : hv ? Rgb(0.38f, 0.58f, 1.0f) : C_ACCENT;
        FillRound(L.btn[b], 5, c);
        TextCenter(BtnText(b), g_fText, L.btn[b], Rgb(1, 1, 1, g_running ? 0.7f : 1));
    }

    // --- Arama kutusu (yazı alanı Windows'un kendi kutusu) + filtreler ---
    FillRound(L.search, 5, C_BG);
    StrokeRound(L.search, 5, GetFocus() == g_edit ? C_ACCENT : C_LINE);
    for (int i = 0; i < NPILL; i++) {
        Pill& p = g_pills[i];
        bool on = *p.on, hv = g_hover.k == K_PILL && g_hover.i == i;
        FillRound(L.pill[i], 14, on ? Alpha(p.col, hv ? 0.30f : 0.22f) : hv ? C_HOVER : C_PANEL);
        StrokeRound(L.pill[i], 14, on ? p.col : C_LINE);
        TextCenter(PillText(i), g_fText, L.pill[i], on ? p.col : (*p.count ? C_TEXT : C_DIM));
    }

    // --- Tablo başlığı ---
    Fill(L.head, C_PANEL);
    g_rt->PushAxisAlignedClip(L.head, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int c = 0; c < NC; c++) {
        if (g_colOff[c]) continue;
        float cx = L.head.left + ColX(c) - g_scrollX;
        if (g_hover.k == K_HEAD && g_hover.i == c) Fill(R(cx, L.head.top, g_colW[c], kHeadH), Rgb(1, 1, 1, 0.04f));
        std::wstring t = kColName[c];
        if (c == g_sortCol) t += g_asc ? L"  \u25B2" : L"  \u25BC";
        Text(t, g_fText, R(cx + 8, L.head.top, g_colW[c] - 16, kHeadH), C_DIM);
        if ((g_hover.k == K_HDIV || g_press.k == K_HDIV) && (g_press.k == K_HDIV ? g_press.i : g_hover.i) == c)
            Fill(R(cx + g_colW[c] - 1, L.head.top + 4, 2, kHeadH - 8), C_ACCENT);
    }
    g_rt->PopAxisAlignedClip();

    // --- Satırlar (sadece görünenler) ---
    g_rt->PushAxisAlignedClip(L.body, D2D1_ANTIALIAS_MODE_ALIASED);
    if (g_vis.empty() && ph > 0)
        Text(g_rows.empty() ? L"No downloads found." : L"No downloads match. Clear the search or filters.", g_fText, R(L.body.left + 8, L.body.top, 600, kRowH), C_DIM);
    int first = std::max(0, int(g_scrollY / kRowH)), last = std::min<int>((int)g_vis.size(), int((g_scrollY + (L.body.bottom - L.body.top)) / kRowH) + 1);
    float rowW = std::max(L.contentW - g_scrollX, L.body.right - L.body.left);
    for (int k = first; k < last; k++) {
        const Row& r = g_rows[g_vis[k]];
        float y = L.body.top + k * kRowH - g_scrollY, x0 = L.body.left - g_scrollX;
        bool sel = r.key == g_sel;
        if (sel) Fill(R(L.body.left, y, rowW, kRowH), C_ROW_SEL);
        else if (r.red) Fill(R(L.body.left, y, rowW, kRowH), C_ROW_RED);
        if (g_hover.k == K_ROW && g_hover.i == k && !g_menu) Fill(R(L.body.left, y, rowW, kRowH), Rgb(1, 1, 1, 0.055f));

        // 1. sütun: simge + ad
        if (ID2D1Bitmap* ic = FileIcon(r)) g_rt->DrawBitmap(ic, R(x0 + 8, y + (kRowH - 16) / 2, 16, 16), r.it.exists == 1 ? 1.f : 0.45f);
        Text(r.it.t[C_FILE], g_fText, R(x0 + 31, y, g_colW[0] - 39, kRowH), r.col[C_FILE]);
        for (int c = 1; c < NC; c++) {
            if (g_colOff[c]) continue;
            float cx = x0 + ColX(c);
            if (cx > L.body.right || cx + g_colW[c] < L.body.left) continue;
            bool empty = r.it.t[c].empty();
            Text(empty ? L"-" : r.it.t[c], g_fText, R(cx + 8, y, g_colW[c] - 16, kRowH), empty ? C_DIM : r.col[c]);
        }
    }
    g_rt->PopAxisAlignedClip();

    // --- Kaydırma çubukları ---
    auto thumbCol = [](Kind k) { return g_press.k == k ? C_ACCENT : g_hover.k == k ? Rgb(0.26f, 0.29f, 0.36f) : Rgb(0.20f, 0.22f, 0.28f); };
    if (L.needV) FillRound(ThumbV(L), 3, thumbCol(K_VTHUMB));
    if (L.needH) FillRound(ThumbH(L), 3, thumbCol(K_HTHUMB));

    // --- Alt durum çubuğu ---
    Fill(R(0, L.H - kFooterH, L.W, kFooterH), C_PANEL);
    Fill(R(0, L.H - kFooterH, L.W, 1), C_LINE);
    {
        wchar_t st[400];
        if (ph == 0) swprintf(st, 400, L"Reading browser history...");
        else swprintf(st, 400, L"Showing %d / %d   |   %d deleted   |   %d on disk   |   %d not in history",
                      (int)g_vis.size(), (int)g_rows.size(), g_cDel, g_cDisk, g_cNoHist);
        Text(st, g_fSmall, R(kPad, L.H - kFooterH, L.W - 200, kFooterH), C_DIM);
    }
    float wb = TextW(g_fText, L"made by ");
    Text(L"made by ", g_fText, R(L.nors.left - wb, L.nors.top, wb + 1, L.nors.bottom - L.nors.top), C_DIM);
    Text(L"Nors", g_fText, R(L.nors.left, L.nors.top, L.nors.right - L.nors.left + 2, L.nors.bottom - L.nors.top), C_ACCENT);
    if (g_hover.k == K_NORS) Fill(R(L.nors.left, L.nors.bottom - 5, L.nors.right - L.nors.left, 1), C_ACCENT);

    // --- Sağ tık menüsü ---
    if (g_menu) {
        FillRound(g_menuRect, 6, C_PANEL);
        StrokeRound(g_menuRect, 6, C_LINE);
        for (int i = 0; i < (int)g_menuItems.size(); i++) {
            D2D1_RECT_F ir = R(g_menuRect.left + 4, g_menuRect.top + 4 + i * kMenuH, g_menuRect.right - g_menuRect.left - 8, kMenuH);
            bool off = g_menuHead && g_colOff[i];
            if (g_hover.k == K_MENU && g_hover.i == i && !(g_menuHead && i == C_FILE)) FillRound(ir, 4, Alpha(C_ACCENT, 0.30f));
            if (g_menuHead) Text(off ? L"" : L"\u2713", g_fText, R(ir.left + 8, ir.top, 16, kMenuH), i == C_FILE ? C_DIM : C_ACCENT);
            Text(g_menuItems[i], g_fText, R(ir.left + (g_menuHead ? 28 : 10), ir.top, ir.right - ir.left - 38, kMenuH),
                 off || (g_menuHead && i == C_FILE) ? C_DIM : C_TEXT);
        }
    }

    // --- İpucu ---
    std::wstring tip;
    if (g_hover.k == K_NORS) tip = L"github.com/norsdev1";
    else if (g_tip && g_hover.k == K_PILL) tip = g_pills[g_hover.i].tip;
    else if (g_tip && g_hover.k == K_ROW && g_hover.i < (int)g_vis.size()) {
        const Item& it = g_rows[g_vis[g_hover.i]].it;
        switch (ColAt(L, g_mx_)) {
        case C_FILE: tip = it.t[C_PATH].empty() ? it.t[C_FILE] : it.t[C_PATH]; break;
        case C_URL: tip = it.chain.empty() ? it.t[C_URL] : L"URL chain:\n" + it.chain; break;
        case C_PAGE: tip = it.t[C_PAGE]; if (!it.referrer.empty() && it.referrer != it.t[C_PAGE]) tip += L"\nReferrer: " + it.referrer; break;
        case C_STATE: tip = it.extra; break;
        }
    }
    if (!tip.empty()) {
        IDWriteTextLayout* tl = nullptr;
        if (SUCCEEDED(g_dw->CreateTextLayout(tip.c_str(), (UINT32)tip.size(), g_fText, 900, 400, &tl))) {
            tl->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            DWRITE_TEXT_METRICS m;
            tl->GetMetrics(&m);
            float tw = m.widthIncludingTrailingWhitespace + 20, th = m.height + 12;
            float tx = std::max(4.f, std::min(g_mx_ + 14, L.W - tw - 4)), ty = g_my_ + 20;
            if (ty + th > L.H - 4) ty = g_my_ - th - 6;
            D2D1_RECT_F box = R(tx, ty, tw, th);
            FillRound(box, 6, C_PANEL);
            StrokeRound(box, 6, C_LINE);
            g_br->SetColor(C_TEXT);
            g_rt->DrawTextLayout({ tx + 10, ty + 6 }, tl, g_br);
            tl->Release();
        }
    }

    if (g_rt->EndDraw() == (HRESULT)D2DERR_RECREATE_TARGET) DropDeviceResources();
    if (g_iconsPending) SetTimer(g_hwnd, TIMER_ICONS, 16, nullptr);   // kalan simgeleri sonraki çizimlerde yükle
}

// ---------------- Arama kutusu ----------------
static void PlaceEdit() {
    Layout L = Lay();
    int h = int(std::round(18 * g_scale));
    SetWindowPos(g_edit, nullptr, int((L.search.left + 12) * g_scale), int(((L.search.top + L.search.bottom) / 2) * g_scale) - h / 2,
                 int((L.search.right - L.search.left - 24) * g_scale), h, SWP_NOZORDER | SWP_NOACTIVATE);
}
static void MakeEditFont() {
    if (g_editFont) DeleteObject(g_editFont);
    g_editFont = CreateFontW(-int(std::round(14 * g_scale)), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
}
static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (m == WM_KEYDOWN) {
        if (w == VK_ESCAPE) { SetWindowTextW(h, L""); return 0; }
        if (w == VK_DOWN || w == VK_TAB || w == VK_F5) { SetFocus(g_hwnd); if (w != VK_TAB) PostMessageW(g_hwnd, WM_KEYDOWN, w, l); return 0; }
    }
    if (m == WM_CHAR && (w == VK_ESCAPE || w == VK_TAB)) return 0;
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) InvalidateRect(g_hwnd, nullptr, FALSE);   // kutunun mavi çerçevesi
    return DefSubclassProc(h, m, w, l);
}

// ---------------- Pencere ----------------
static void Redraw() { InvalidateRect(g_hwnd, nullptr, FALSE); }
static void SetHover(HitT h) {
    if (h == g_hover) return;
    g_hover = h;
    g_tip = false;
    KillTimer(g_hwnd, TIMER_TIP);
    if (h.k == K_PILL || h.k == K_ROW) SetTimer(g_hwnd, TIMER_TIP, 450, nullptr);
    Redraw();
}
static void MoveSel(int to) {
    if (g_vis.empty()) return;
    to = std::clamp(to, 0, (int)g_vis.size() - 1);
    g_sel = g_rows[g_vis[to]].key;
    EnsureVisible(to);
    Redraw();
}
static void Mouse(LPARAM l) { g_mx_ = GET_X_LPARAM(l) / g_scale; g_my_ = GET_Y_LPARAM(l) / g_scale; }

static void OpenLocation(std::wstring p) {
    if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {   // dosya yoksa en yakın var olan klasörü aç
        while (!p.empty() && GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) { size_t s = p.find_last_of(L'\\'); p = s == std::wstring::npos ? L"" : p.substr(0, s); }
        if (!p.empty()) ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + p + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

static void MenuAction(int i) {
    if (g_menuHead) {   // File sütunu hep görünür
        if (i != C_FILE) { g_colOff[i] = !g_colOff[i]; Lay(); }
        return;
    }
    int k = SelIndex();   // sağ tık satırı seçer; tarama yenilenip satır kaybolduysa bir şey yapma
    if (k < 0) return;
    const Item& it = g_rows[g_vis[k]].it;
    switch (g_menuAct[i]) {
    case ACT_NAME: CopyText(it.t[C_FILE]); break;
    case ACT_PATH: CopyText(it.t[C_PATH]); break;
    case ACT_URL: CopyText(it.t[C_URL]); break;
    case ACT_PAGE: CopyText(it.t[C_PAGE]); break;
    case ACT_LOCATE: OpenLocation(it.t[C_PATH]); break;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); Paint(); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(l), HIWORD(l)));
        if (g_edit) PlaceEdit();
        Redraw();
        return 0;
    case WM_DPICHANGED: {
        g_scale = HIWORD(w) / 96.f;
        DropDeviceResources();
        MakeEditFont();
        auto* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        PlaceEdit();
        return 0;
    }
    case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = { LONG(1460 * g_scale), LONG(480 * g_scale) }; return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, RGB(230, 232, 240));
        SetBkColor((HDC)w, RGB(14, 16, 20));
        return (LRESULT)g_editBrush;
    case WM_COMMAND:
        if ((HWND)l == g_edit && HIWORD(w) == EN_CHANGE) {
            int n = GetWindowTextLengthW(g_edit);
            std::wstring t(n + 1, L'\0');
            GetWindowTextW(g_edit, &t[0], n + 1);
            t.resize(n);
            g_query = LowerU8(t);
            g_scrollY = 0;
            Refilter();
            Redraw();
        }
        return 0;
    case WM_TIMER:
        if (w == TIMER_SCAN) {
            bool changed = SyncRows();
            if (changed) Refilter();
            if (changed) Redraw();
            if (!g_running && !changed) { KillTimer(h, TIMER_SCAN); Redraw(); }   // tarama bitti ve son veri alındı
        } else if (w == TIMER_TIP) { KillTimer(h, TIMER_TIP); g_tip = true; Redraw(); }
        else if (w == TIMER_ICONS) { KillTimer(h, TIMER_ICONS); Redraw(); }
        return 0;
    case WM_MOUSEMOVE: {
        Mouse(l);
        TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        Layout L = Lay();
        if (g_press.k == K_HDIV) { g_colW[g_press.i] = std::max(40.f, g_dragOrig + (g_mx_ - g_dragStart)); Redraw(); return 0; }
        if (g_press.k == K_VTHUMB) {
            float vh = L.body.bottom - L.body.top, th = std::max(24.f, vh * vh / std::max(L.contentH, 1.f));
            g_scrollY = g_dragOrig + (g_my_ - g_dragStart) * (L.contentH - vh) / std::max(1.f, vh - th);
            Redraw(); return 0;
        }
        if (g_press.k == K_HTHUMB) {
            float vw = L.hbar.right - L.hbar.left, tw = std::max(24.f, vw * vw / std::max(L.contentW, 1.f));
            g_scrollX = g_dragOrig + (g_mx_ - g_dragStart) * (L.contentW - vw) / std::max(1.f, vw - tw);
            Redraw(); return 0;
        }
        HitT ht = HitTest(L, g_mx_, g_my_);
        if (ht == g_hover && ht.k == K_ROW && g_tip) Redraw();   // ipucu fareyle birlikte hareket eder
        SetHover(ht);
        return 0;
    }
    case WM_MOUSELEAVE: if (!g_press.k) SetHover({}); return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            Kind k = g_press.k ? g_press.k : g_hover.k;
            SetCursor(LoadCursorW(nullptr, k == K_HDIV ? IDC_SIZEWE : (k == K_NORS || k == K_BTN || k == K_PILL) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        Mouse(l);
        Layout L = Lay();
        HitT ht = HitTest(L, g_mx_, g_my_);
        if (g_menu) {
            bool keep = g_menuHead && ht.k == K_MENU;   // sütun menüsü açık kalır, birden çok sütun değiştirilebilsin
            if (ht.k == K_MENU) MenuAction(ht.i);
            g_menu = keep;
            SetHover(HitTest(Lay(), g_mx_, g_my_));
            Redraw();
            return 0;
        }
        SetFocus(h);
        g_press = ht;
        SetCapture(h);
        if (ht.k == K_HDIV) { g_dragStart = g_mx_; g_dragOrig = g_colW[ht.i]; }
        else if (ht.k == K_VTHUMB) { g_dragStart = g_my_; g_dragOrig = g_scrollY; }
        else if (ht.k == K_HTHUMB) { g_dragStart = g_mx_; g_dragOrig = g_scrollX; }
        else if (ht.k == K_VTRACK) g_scrollY += (g_my_ < ThumbV(L).top ? -1 : 1) * (L.body.bottom - L.body.top);
        else if (ht.k == K_HTRACK) g_scrollX += (g_mx_ < ThumbH(L).left ? -1 : 1) * (L.body.right - L.body.left);
        else if (ht.k == K_ROW) {
            g_sel = g_rows[g_vis[ht.i]].key;
            if (m == WM_LBUTTONDBLCLK) OpenLocation(g_rows[g_vis[ht.i]].it.t[C_PATH]);   // çift tık: dosyanın konumu
        }
        Redraw();
        return 0;
    }
    case WM_LBUTTONUP: {
        Mouse(l);
        HitT pressed = g_press;
        g_press = {};
        ReleaseCapture();
        HitT ht = HitTest(Lay(), g_mx_, g_my_);
        if (ht == pressed) {
            if (ht.k == K_BTN) { if (!g_running) StartScan(); }
            else if (ht.k == K_PILL) { *g_pills[ht.i].on = !*g_pills[ht.i].on; g_scrollY = 0; Refilter(); }
            else if (ht.k == K_HEAD && ht.i >= 0) {   // aynı başlık: ters çevir; zaman: yeniden eskiye, diğerleri A-Z
                if (g_sortCol == ht.i) g_asc = !g_asc;
                else { g_sortCol = ht.i; g_asc = !(ht.i == C_START); }
                SortRows();
            } else if (ht.k == K_NORS) ShellExecuteW(nullptr, L"open", L"https://github.com/norsdev1", nullptr, nullptr, SW_SHOWNORMAL);
        }
        SetHover(ht);
        Redraw();
        return 0;
    }
    case WM_RBUTTONDOWN: {
        Mouse(l);
        g_menu = false;
        Layout L = Lay();
        HitT ht = HitTest(L, g_mx_, g_my_);
        g_menuItems.clear(); g_menuAct.clear();
        if (ht.k == K_ROW) {
            g_menuHead = false;
            const Item& it = g_rows[g_vis[ht.i]].it;
            g_sel = g_rows[g_vis[ht.i]].key;
            g_menuItems = { L"Copy name", L"Copy path" }; g_menuAct = { ACT_NAME, ACT_PATH };
            if (!it.t[C_URL].empty()) { g_menuItems.push_back(L"Copy download URL"); g_menuAct.push_back(ACT_URL); }
            if (!it.t[C_PAGE].empty()) { g_menuItems.push_back(L"Copy web page"); g_menuAct.push_back(ACT_PAGE); }
            if (!it.t[C_PATH].empty()) { g_menuItems.push_back(L"Open file location"); g_menuAct.push_back(ACT_LOCATE); }
        } else if (ht.k == K_HEAD || ht.k == K_HDIV) {
            g_menuHead = true;
            for (int c = 0; c < NC; c++) g_menuItems.push_back(kColName[c]);
        }
        if (!g_menuItems.empty()) {
            float mw = 190, mh = g_menuItems.size() * kMenuH + 8;
            g_menuRect = R(std::min(g_mx_, L.W - mw - 4), std::min(g_my_, L.H - mh - 4), mw, mh);
            g_menu = true;
        }
        SetHover(HitTest(L, g_mx_, g_my_));
        Redraw();
        return 0;
    }
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        float d = GET_WHEEL_DELTA_WPARAM(w) / 120.f;
        bool horiz = m == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(w) & MK_SHIFT);
        if (horiz) g_scrollX += (m == WM_MOUSEHWHEEL ? d : -d) * 60;
        else g_scrollY -= d * 3 * kRowH;
        g_menu = false;
        g_tip = false;
        Lay();   // kaydırmayı sınırla
        Redraw();
        return 0;
    }
    case WM_KEYDOWN: {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        int k = SelIndex();
        Layout L = Lay();
        int page = std::max(1, int((L.body.bottom - L.body.top) / kRowH) - 1);
        switch (w) {
        case VK_ESCAPE: if (g_menu) { g_menu = false; Redraw(); } return 0;
        case VK_F5: if (!g_running) StartScan(); Redraw(); return 0;
        case VK_TAB: SetFocus(g_edit); return 0;
        case 'F': if (ctrl) { SetFocus(g_edit); SendMessageW(g_edit, EM_SETSEL, 0, -1); } return 0;
        case 'C': if (ctrl && k >= 0) CopyText(g_rows[g_vis[k]].it.t[C_PATH]); return 0;
        case VK_RETURN: if (k >= 0) OpenLocation(g_rows[g_vis[k]].it.t[C_PATH]); return 0;
        case VK_UP: MoveSel(k < 0 ? 0 : k - 1); return 0;
        case VK_DOWN: MoveSel(k < 0 ? 0 : k + 1); return 0;
        case VK_PRIOR: MoveSel(k < 0 ? 0 : k - page); return 0;
        case VK_NEXT: MoveSel(k < 0 ? 0 : k + page); return 0;
        case VK_HOME: MoveSel(0); return 0;
        case VK_END: MoveSel((int)g_vis.size() - 1); return 0;
        }
        break;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);   // boş kart okuyucu vb. için "Disk yok" penceresi açılmasın
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);               // dosya simgeleri ve WIC için
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic));
    if (!g_d2d || !g_dw || !g_wic) { MessageBoxW(nullptr, L"Could not start Direct2D.", L"BrowserDownloadsView", MB_ICONERROR); return 1; }
    g_fText = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.5f);
    g_fTitle = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15);
    g_fSmall = MakeFormat(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 12.5f);

    WNDCLASSEXW wc{ sizeof(wc), CS_DBLCLKS, WndProc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"BrowserDownloadsView", nullptr };
    RegisterClassExW(&wc);
    HDC sdc = GetDC(nullptr);
    g_scale = GetDeviceCaps(sdc, LOGPIXELSX) / 96.f;
    ReleaseDC(nullptr, sdc);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"BrowserDownloadsView", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             int(1540 * g_scale), int(820 * g_scale), nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    if (UINT dpi = GetDpiForWindow(g_hwnd)) g_scale = dpi / 96.f;
    BOOL dark = TRUE;   // koyu başlık çubuğu (Win10 20H1+ / Win11)
    DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    g_editBrush = CreateSolidBrush(RGB(14, 16, 20));
    g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, g_hwnd, nullptr, inst, nullptr);
    MakeEditFont();
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search name, URL, path or browser");
    SetWindowSubclass(g_edit, EditProc, 1, 0);
    PlaceEdit();

    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);
    StartScan();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    ExitProcess(0);   // tarama thread'i hâlâ çalışıyor olabilir
}
