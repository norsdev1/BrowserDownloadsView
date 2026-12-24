// Finds the browser profiles on this PC and turns their downloads into rows.
// Also reads the "Zone.Identifier" mark Windows puts on downloaded files, which survives a history wipe.
#include <shlobj.h>

#include <algorithm>
#include <unordered_set>

#include "app.h"
#include "parse.h"

static std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::wstring Lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

static std::wstring FmtTime(int64_t ft) {
    if (ft <= 0) return L"-";
    FILETIME u{(DWORD)ft, (DWORD)(ft >> 32)};
    SYSTEMTIME s, l;
    if (!FileTimeToSystemTime(&u, &s) || !SystemTimeToTzSpecificLocalTime(nullptr, &s, &l)) return L"-";
    wchar_t b[32];
    swprintf(b, 32, L"%02d.%02d.%04d %02d:%02d:%02d", l.wDay, l.wMonth, l.wYear, l.wHour, l.wMinute, l.wSecond);
    return b;
}

static bool InList(const std::wstring& e, const wchar_t* const* list) {
    for (; *list; list++) if (e == *list) return true;
    return false;
}
static const wchar_t* kExe[] = {L"exe", L"dll", L"sys", L"msi", L"bat", L"cmd", L"ps1", L"vbs", L"js", L"jar", L"scr", L"com",
                                L"cpl", L"ocx", L"drv", L"ahk", L"lua", L"py", L"hta", L"reg", L"lnk", nullptr};
static const wchar_t* kArchive[] = {L"zip", L"rar", L"7z", L"tar", L"gz", L"xz", L"bz2", L"iso", L"cab", L"img", L"vhd", nullptr};

static std::string ReadAll(const std::wstring& path) {
    std::string out;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    LARGE_INTEGER sz;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (1LL << 31)) {
        out.resize((size_t)sz.QuadPart);
        size_t got = 0;
        DWORD n;
        while (got < out.size() && ReadFile(h, &out[got], (DWORD)std::min<size_t>(out.size() - got, 1 << 24), &n, nullptr) && n)
            got += n;
        out.resize(got);
    }
    CloseHandle(h);
    return out;
}

static bool FileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

struct SourceDb { std::wstring browser, profile, user, path; int kind; };
struct UserDir { std::wstring name, dir; };

static std::vector<UserDir> Users() {
    std::vector<UserDir> out;
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        wchar_t sid[256];
        for (DWORD i = 0;; i++) {
            DWORD n = 256;
            if (RegEnumKeyExW(k, i, sid, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            if (wcsncmp(sid, L"S-1-5-21-", 9) != 0) continue;  // real user accounts only
            wchar_t raw[MAX_PATH], exp[MAX_PATH];
            DWORD sz = sizeof(raw);
            if (RegGetValueW(k, sid, L"ProfileImagePath", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, raw, &sz) != ERROR_SUCCESS) continue;
            ExpandEnvironmentStringsW(raw, exp, MAX_PATH);
            std::wstring d = exp;
            if (FileExists(d)) out.push_back({d.substr(d.find_last_of(L'\\') + 1), d});
        }
        RegCloseKey(k);
    }
    if (out.empty()) {  // no admin rights: at least the current user
        wchar_t p[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, 0, p))) {
            std::wstring d = p;
            out.push_back({d.substr(d.find_last_of(L'\\') + 1), d});
        }
    }
    return out;
}

template <class F> static void ForEachDir(const std::wstring& dir, F fn) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        fn(dir + L"\\" + fd.cFileName, std::wstring(fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static std::vector<SourceDb> FindDatabases(const std::vector<UserDir>& users) {
    struct Root { const wchar_t* browser; const wchar_t* rel; int kind; };
    static const Root roots[] = {
        {L"Chrome", L"AppData\\Local\\Google\\Chrome\\User Data", 0},
        {L"Edge", L"AppData\\Local\\Microsoft\\Edge\\User Data", 0},
        {L"Brave", L"AppData\\Local\\BraveSoftware\\Brave-Browser\\User Data", 0},
        {L"Opera GX", L"AppData\\Roaming\\Opera Software\\Opera GX Stable", 0},
        {L"Firefox", L"AppData\\Roaming\\Mozilla\\Firefox\\Profiles", 1},
    };
    std::vector<SourceDb> out;
    for (auto& u : users)
        for (auto& r : roots) {
            std::wstring root = u.dir + L"\\" + r.rel;
            if (!FileExists(root)) continue;
            auto add = [&](const std::wstring& file, const std::wstring& profile) {
                if (FileExists(file)) out.push_back({r.browser, profile, u.name, file, r.kind});
            };
            if (r.kind == 1) { ForEachDir(root, [&](const std::wstring& d, const std::wstring& n) { add(d + L"\\places.sqlite", n); }); continue; }
            add(root + L"\\History", L"Default");  // Opera keeps its main profile in the root folder
            ForEachDir(root, [&](const std::wstring& d, const std::wstring& n) { add(d + L"\\History", n); });
            ForEachDir(root + L"\\_side_profiles", [&](const std::wstring& d, const std::wstring& n) { add(d + L"\\History", L"Side\\" + n); });
            ForEachDir(root + L"\\Snapshots", [&](const std::wstring& v, const std::wstring& vn) {
                ForEachDir(v, [&](const std::wstring& d, const std::wstring& n) { add(d + L"\\History", L"Snapshot " + vn + L"\\" + n); });
            });
        }
    return out;
}

static std::wstring ExtOf(const std::wstring& name) {
    size_t d = name.rfind(L'.');
    return d == std::wstring::npos ? L"" : Lower(name.substr(d + 1));
}

// Fills the on-disk status shared by every source.
static void FillDisk(Item& it, const std::wstring& path) {
    std::wstring ext = ExtOf(it.t[C_FILE]);
    it.exe = InList(ext, kExe);
    it.archive = InList(ext, kArchive);
    it.t[C_STATUS] = L"-";
    // UNC paths can hang for a long time on dead shares, so they stay unknown.
    if (path.empty() || path.compare(0, 2, L"\\\\") == 0) return;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && !(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        it.exists = 1;
        it.t[C_STATUS] = L"On disk";
    } else {
        it.exists = 0;
        it.t[C_STATUS] = L"Deleted";
    }
}

static Item FromDownload(const Download& d, const SourceDb& s) {
    Item it;
    std::wstring path = Utf8ToW(d.targetPath);
    size_t sl = path.find_last_of(L"\\/");
    std::wstring name = sl == std::wstring::npos ? path : path.substr(sl + 1);
    if (name.empty() && !d.url.empty()) {
        std::wstring u = Utf8ToW(d.url);
        u = u.substr(0, u.find_first_of(L"?#"));
        name = u.substr(u.find_last_of(L'/') + 1);
    }
    it.t[C_FILE] = name;
    it.startFt = d.start;
    it.t[C_START] = FmtTime(d.start);
    it.t[C_STATE] = !d.stateText.empty() ? Utf8ToW(d.stateText) : *ChromiumStateName(d.state) ? Utf8ToW(ChromiumStateName(d.state)) : L"-";
    it.t[C_BROWSER] = s.browser;
    it.t[C_PROFILE] = s.profile;
    it.t[C_USER] = s.user;
    it.t[C_URL] = Utf8ToW(d.url);
    it.t[C_PAGE] = Utf8ToW(d.tabUrl);
    it.t[C_PATH] = path;
    it.source = d.deleted ? SRC_RECOVERED : SRC_HISTORY;
    it.t[C_SOURCE] = d.deleted ? L"Recovered (deleted)" : L"History";
    for (auto& u : d.chain) { if (!it.chain.empty()) it.chain += L"\n"; it.chain += Utf8ToW(u); }
    it.referrer = Utf8ToW(d.referrer);
    if (d.kind == 0 && d.danger > 0) it.extra += L"Danger: " + Utf8ToW(ChromiumDangerName(d.danger));
    if (d.kind == 0 && d.interrupt > 0) it.extra += (it.extra.empty() ? L"" : L"\n") + std::wstring(L"Interrupt: ") + Utf8ToW(ChromiumInterruptName(d.interrupt));
    if (!d.mime.empty()) it.extra += (it.extra.empty() ? L"" : L"\n") + std::wstring(L"MIME: ") + Utf8ToW(d.mime);
    it.extra += (it.extra.empty() ? L"" : L"\n") + std::wstring(L"Database: ") + s.path;
    FillDisk(it, path);
    return it;
}

// Zone.Identifier: "ZoneId=3", "ReferrerUrl=...", "HostUrl=..." lines in an alternate data stream.
static std::wstring ZoneValue(const std::string& z, const char* key) {
    size_t p = z.find(key);
    if (p == std::string::npos) return L"";
    p += strlen(key);
    size_t e = z.find_first_of("\r\n", p);
    return Utf8ToW(z.substr(p, e == std::string::npos ? std::string::npos : e - p));
}

static void ScanZone(const std::wstring& dir, int depth, const std::wstring& user, const std::unordered_set<std::wstring>& known,
                     std::unordered_set<std::wstring>& done, std::vector<Item>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 3) ScanZone(p, depth + 1, user, known, done, out);
            continue;
        }
        std::wstring lp = Lower(p);
        if (known.count(lp) || !done.insert(lp).second) continue;
        std::string z = ReadAll(p + L":Zone.Identifier");
        if (z.find("ZoneId=") == std::string::npos) continue;
        Item it;
        it.t[C_FILE] = fd.cFileName;
        it.startFt = ((int64_t)fd.ftCreationTime.dwHighDateTime << 32) | fd.ftCreationTime.dwLowDateTime;  // file created = download time
        it.t[C_START] = FmtTime(it.startFt);
        it.t[C_STATE] = L"-";
        it.t[C_BROWSER] = L"-";
        it.t[C_PROFILE] = L"-";
        it.t[C_USER] = user;
        it.t[C_URL] = ZoneValue(z, "HostUrl=");
        it.t[C_PAGE] = ZoneValue(z, "ReferrerUrl=");
        it.t[C_PATH] = p;
        it.source = SRC_ZONE;
        it.t[C_SOURCE] = L"Zone.Identifier";
        it.extra = L"Not in any browser history.\nWindows marked this file as downloaded (ZoneId=" + ZoneValue(z, "ZoneId=") + L").";
        FillDisk(it, p);
        out.push_back(std::move(it));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::vector<Item> LoadAll() {
    std::vector<Item> items;
    auto users = Users();
    std::unordered_set<std::wstring> seen;  // user|browser|guid, so snapshot copies do not duplicate live rows
    for (auto& s : FindDatabases(users)) {
        std::string db = ReadAll(s.path);
        if (db.empty()) continue;
        std::string err;
        std::vector<Download> list;
        if (s.kind == 0) {
            // Chromium normally uses a rollback journal; a "-wal" file is applied too in case a build turned WAL on.
            list = ParseChromium(db, ReadAll(s.path + L"-journal"), ReadAll(s.path + L"-wal"), err);
        } else {
            list = ParseFirefox(db, ReadAll(s.path + L"-wal"), err);
        }
        for (auto& d : list) {
            if (!d.guid.empty() && !seen.insert(s.user + L"|" + s.browser + L"|" + Utf8ToW(d.guid)).second) continue;
            items.push_back(FromDownload(d, s));
        }
    }
    std::unordered_set<std::wstring> known, done;
    for (auto& it : items) if (it.exists == 1) known.insert(Lower(it.t[C_PATH]));
    for (auto& u : users) {
        ScanZone(u.dir + L"\\Downloads", 0, u.name, known, done, items);
        ScanZone(u.dir + L"\\Desktop", 2, u.name, known, done, items);  // Desktop: only top level + one folder down
    }
    // The current user's Downloads / Desktop may have been moved (another drive, OneDrive\Desktop).
    wchar_t un[256];
    DWORD n = 256;
    std::wstring me = GetUserNameW(un, &n) ? un : L"-";
    const KNOWNFOLDERID* ids[] = {&FOLDERID_Downloads, &FOLDERID_Desktop};
    for (int i = 0; i < 2; i++) {
        wchar_t* p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(*ids[i], 0, nullptr, &p))) ScanZone(p, i == 0 ? 0 : 2, me, known, done, items);
        CoTaskMemFree(p);
    }
    return items;
}
