#include "parse.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "sqlite_reader.h"

using sq::Row;

static const int64_t kEpochDiffUs = 11644473600000000LL;  // 1601 -> 1970 in microseconds

static bool LooksLikeUrl(const std::string& s) {
    static const char* pre[] = {"http://", "https://", "ftp://", "blob:", "data:", "file:", "filesystem:", "chrome-extension://"};
    for (auto p : pre) if (s.compare(0, strlen(p), p) == 0) return true;
    return false;
}

const char* ChromiumStateName(int s) {
    switch (s) {
        case 0: return "In progress";
        case 1: return "Complete";
        case 2: return "Canceled";
        case 3: return "Interrupted";
        case 4: return "Interrupted";
    }
    return "";
}

const char* ChromiumDangerName(int d) {
    static const char* n[] = {"Safe", "Dangerous file", "Dangerous URL", "Dangerous content", "Maybe dangerous",
                              "Uncommon content", "Kept by user", "Dangerous host", "Potentially unwanted",
                              "Allowed by policy", "Scanning", "Blocked (password protected)", "Blocked (too large)",
                              "Sensitive content warning", "Sensitive content blocked", "Deep scanned safe",
                              "Opened dangerous", "Prompt for scanning", "Blocked (unsupported type)",
                              "Dangerous account compromise", "Deep scan failed", "Local password scanning",
                              "Async local password scanning", "Blocked (scan failed)"};
    if (d >= 0 && d < (int)(sizeof(n) / sizeof(n[0]))) return n[d];
    return "";
}

const char* ChromiumInterruptName(int r) {
    switch (r) {
        case 0: return "";
        case 1: return "File failed";
        case 2: return "Access denied";
        case 3: return "No disk space";
        case 5: return "Path too long";
        case 6: return "File too large";
        case 7: return "Virus detected";
        case 10: return "Transient error";
        case 11: return "Blocked";
        case 12: return "Security check failed";
        case 13: return "File too short";
        case 14: return "Hash mismatch";
        case 15: return "Same as source";
        case 20: return "Network failed";
        case 21: return "Network timeout";
        case 22: return "Network disconnected";
        case 23: return "Server down";
        case 24: return "Invalid request";
        case 30: return "Server failed";
        case 31: return "No range support";
        case 33: return "Bad content";
        case 34: return "Unauthorized";
        case 35: return "Certificate problem";
        case 36: return "Forbidden";
        case 37: return "Server unreachable";
        case 38: return "Length mismatch";
        case 39: return "Cross-origin redirect";
        case 40: return "Canceled by user";
        case 41: return "Browser shutdown";
        case 50: return "Browser crash";
    }
    return "Other";
}

// ---------------------------------------------------------------- Chromium

namespace {

struct ChromeCols {
    int id, guid, cur, tgt, start, state, danger, intr, referrer, tab, mime;
    explicit ChromeCols(const sq::Table* t) {
        auto c = [&](const char* n) { return t ? t->Col(n) : -1; };
        id = c("id"); guid = c("guid"); cur = c("current_path"); tgt = c("target_path"); start = c("start_time");
        state = c("state"); danger = c("danger_type"); intr = c("interrupt_reason"); referrer = c("referrer");
        tab = c("tab_url"); mime = c("mime_type");
    }
};

const sq::Value kNull;
const sq::Value& At(const Row& r, int i) { return (i >= 0 && i < (int)r.size()) ? r[i] : kNull; }

int64_t ChromeTime(const sq::Value& v) {
    int64_t us = v.AsInt();
    return us > 0 ? us * 10 : 0;
}

Download FromChromeRow(const Row& r, const ChromeCols& c) {
    Download d;
    d.kind = 0;
    d.guid = At(r, c.guid).s;
    d.targetPath = At(r, c.tgt).s;
    if (d.targetPath.empty()) d.targetPath = At(r, c.cur).s;  // still downloading: only the temp path is set
    d.start = ChromeTime(At(r, c.start));
    if (At(r, c.state).type) d.state = (int)At(r, c.state).AsInt();
    if (At(r, c.danger).type) d.danger = (int)At(r, c.danger).AsInt();
    if (At(r, c.intr).type) d.interrupt = (int)At(r, c.intr).AsInt();
    d.referrer = At(r, c.referrer).s;
    d.tabUrl = At(r, c.tab).s;
    d.mime = At(r, c.mime).s;
    return d;
}

bool IsGuid(const std::string& s) {
    if (s.size() != 36) return false;
    for (size_t i = 0; i < 36; i++) {
        char ch = s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (ch != '-') return false; }
        else if (!isxdigit((unsigned char)ch)) return false;
    }
    return true;
}

// Tries to read the [payload length][rowid] varints that sit right before a record header.
bool RowidBefore(const uint8_t* buf, size_t pos, size_t recLen, int64_t& rowid) {
    for (int rl = 1; rl <= 3; rl++)
        for (int pl = 1; pl <= 3; pl++) {
            if (pos < (size_t)(rl + pl)) continue;
            const uint8_t* p = buf + pos - rl - pl;
            uint64_t plen, rid;
            if (sq::Varint(p, p + pl, plen) != pl) continue;
            if (sq::Varint(p + pl, p + pl + rl, rid) != rl) continue;
            if (plen == recLen && rid > 0) { rowid = (int64_t)rid; return true; }
        }
    return false;
}

struct Carved { Download d; int64_t rowid; };

// Finds download records that are no longer in the live table (freed pages, freeblocks, journal copies).
void CarveDownloads(const std::string& bytes, const ChromeCols& c, std::vector<Carved>& out) {
    if (c.guid != 1 || c.id != 0) return;  // pattern below relies on the standard column order
    const uint8_t* b = (const uint8_t*)bytes.data();
    size_t n = bytes.size();
    for (size_t pos = 0; pos + 3 < n; pos++) {
        // header size (1 byte varint), id = NULL (rowid alias), guid = 36-byte text (serial 85)
        if (b[pos + 1] != 0x00 || b[pos + 2] != 0x55 || b[pos] < 16 || b[pos] > 127) continue;
        Row r;
        size_t used = 0;
        if (!sq::ParseRecord(b + pos, n - pos, r, &used)) continue;
        if ((int)r.size() <= std::max(c.tgt, c.start)) continue;
        if (!IsGuid(At(r, c.guid).s)) continue;
        if (At(r, c.tgt).type != 3 || At(r, c.start).type != 1) continue;
        int64_t st = At(r, c.start).i;
        if (st < 12000000000000000LL || st > 14500000000000000LL) continue;
        Carved cv;
        cv.d = FromChromeRow(r, c);
        cv.d.deleted = true;
        cv.rowid = 0;
        RowidBefore(b, pos, used, cv.rowid);
        out.push_back(cv);
        pos += used - 1;
    }
}

// Finds url-chain records for the given rowids in raw bytes.
void CarveChains(const std::string& bytes, const std::unordered_set<int64_t>& want,
                 std::map<int64_t, std::map<int64_t, std::string>>& out) {
    const uint8_t* b = (const uint8_t*)bytes.data();
    size_t n = bytes.size();
    for (size_t pos = 0; pos + 4 < n; pos++) {
        if (b[pos] != 4 && b[pos] != 5) continue;
        uint8_t tid = b[pos + 1], tix = b[pos + 2];
        if (!((tid >= 1 && tid <= 6) || tid == 9)) continue;
        if (!((tix >= 1 && tix <= 2) || tix == 8 || tix == 9)) continue;
        Row r;
        size_t used;
        if (!sq::ParseRecord(b + pos, n - pos, r, &used) || r.size() != 3 || r[2].type != 3) continue;
        if (!want.count(r[0].i) || !LooksLikeUrl(r[2].s)) continue;
        out[r[0].i].emplace(r[1].i, r[2].s);
    }
}

}  // namespace

std::vector<Download> ParseChromium(const std::string& dbBytes, const std::string& journal, const std::string& wal, std::string& err) {
    std::vector<Download> res;
    sq::Db db;
    if (!db.Open(dbBytes, wal)) { err = db.err; return res; }
    const sq::Table* dl = db.Find("downloads");
    if (!dl) { err = "no downloads table"; return res; }
    ChromeCols c(dl);

    std::map<int64_t, std::map<int64_t, std::string>> chains;
    if (const sq::Table* ch = db.Find("downloads_url_chains")) {
        int ci = ch->Col("id"), cx = ch->Col("chain_index"), cu = ch->Col("url");
        db.Scan(*ch, [&](int64_t, Row& r) { chains[At(r, ci).AsInt()][At(r, cx).AsInt()] = At(r, cu).s; });
    }

    std::unordered_set<std::string> liveGuids;
    std::unordered_set<int64_t> liveIds;
    db.Scan(*dl, [&](int64_t rowid, Row& r) {
        Download d = FromChromeRow(r, c);
        auto it = chains.find(rowid);
        if (it != chains.end()) for (auto& kv : it->second) d.chain.push_back(kv.second);
        if (!d.chain.empty()) d.url = d.chain.back();
        liveIds.insert(rowid);
        if (!d.guid.empty()) liveGuids.insert(d.guid);
        res.push_back(std::move(d));
    });

    // Deleted records: carve the database file and its rollback journal.
    std::vector<Carved> carved;
    CarveDownloads(db.Bytes(), c, carved);
    CarveDownloads(journal, c, carved);
    CarveDownloads(wal, c, carved);
    std::unordered_set<std::string> seen;
    std::unordered_set<int64_t> want;
    std::vector<Carved> keep;
    for (auto& cv : carved) {
        if (liveGuids.count(cv.d.guid) || !seen.insert(cv.d.guid).second) continue;
        if (cv.rowid && !liveIds.count(cv.rowid)) want.insert(cv.rowid);
        keep.push_back(std::move(cv));
    }
    if (!want.empty()) {
        std::map<int64_t, std::map<int64_t, std::string>> dchains;
        CarveChains(db.Bytes(), want, dchains);
        CarveChains(journal, want, dchains);
        CarveChains(wal, want, dchains);
        for (auto& cv : keep) {
            auto it = dchains.find(cv.rowid);
            if (cv.rowid && !liveIds.count(cv.rowid) && it != dchains.end())
                for (auto& kv : it->second) cv.d.chain.push_back(kv.second);
            if (!cv.d.chain.empty()) cv.d.url = cv.d.chain.back();
        }
    }
    for (auto& cv : keep) res.push_back(std::move(cv.d));
    return res;
}

// ---------------------------------------------------------------- Firefox

namespace {

std::string FileUriToPath(const std::string& uri) {
    std::string s = uri;
    if (s.compare(0, 8, "file:///") == 0) s = s.substr(8);
    else if (s.compare(0, 7, "file://") == 0) s = "\\\\" + s.substr(7);  // UNC
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            o += s[i] == '/' ? '\\' : s[i];
        }
    }
    return o;
}

bool JsonNum(const std::string& j, const char* key, int64_t& v) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos) return false;
    p = j.find(':', p + k.size());
    if (p == std::string::npos) return false;
    p = j.find_first_not_of(" \t", p + 1);
    if (p == std::string::npos) return false;
    if (j.compare(p, 4, "true") == 0) { v = 1; return true; }
    if (j.compare(p, 5, "false") == 0) { v = 0; return true; }
    char* e;
    double d = strtod(j.c_str() + p, &e);
    if (e == j.c_str() + p) return false;
    v = (int64_t)d;
    return true;
}

const char* FirefoxState(int s) {
    switch (s) {
        case 0: return "In progress";
        case 1: return "Complete";
        case 2: return "Failed";
        case 3: return "Canceled";
        case 4: return "Paused";
        case 6: return "Blocked (parental)";
        case 8: return "Blocked (dirty)";
    }
    return "";
}

}  // namespace

std::vector<Download> ParseFirefox(const std::string& dbBytes, const std::string& wal, std::string& err) {
    std::vector<Download> res;
    sq::Db db;
    if (!db.Open(dbBytes, wal)) { err = db.err; return res; }
    const sq::Table* attrs = db.Find("moz_anno_attributes");
    const sq::Table* annos = db.Find("moz_annos");
    const sq::Table* places = db.Find("moz_places");
    const sq::Table* visits = db.Find("moz_historyvisits");
    if (!attrs || !annos || !places) { err = "not a Firefox places database"; return res; }

    int64_t destAttr = -1, metaAttr = -1, nameAttr = -1;
    db.Scan(*attrs, [&](int64_t rowid, Row& r) {
        const std::string& n = At(r, attrs->Col("name")).s;
        if (n == "downloads/destinationFileURI") destAttr = rowid;
        else if (n == "downloads/metaData") metaAttr = rowid;
        else if (n == "downloads/destinationFileName") nameAttr = rowid;
    });
    if (destAttr < 0) return res;  // profile never downloaded anything

    struct Ff { std::string dest, name, meta; int64_t added = 0, modified = 0; };
    std::map<int64_t, Ff> byPlace;
    int cp = annos->Col("place_id"), ca = annos->Col("anno_attribute_id"), cc = annos->Col("content"),
        cd = annos->Col("dateAdded"), cm = annos->Col("lastModified");
    db.Scan(*annos, [&](int64_t, Row& r) {
        int64_t a = At(r, ca).AsInt();
        if (a != destAttr && a != metaAttr && a != nameAttr) return;
        Ff& f = byPlace[At(r, cp).AsInt()];
        if (a == destAttr) { f.dest = At(r, cc).s; f.added = At(r, cd).AsInt(); f.modified = At(r, cm).AsInt(); }
        else if (a == metaAttr) f.meta = At(r, cc).s;
        else f.name = At(r, cc).s;
    });

    // Referrer = page of the visit this download visit (type 7) came from.
    struct V { int64_t place, from, type; };
    std::unordered_map<int64_t, V> vis;
    std::unordered_map<int64_t, int64_t> dlFrom;  // download place -> from_visit id
    if (visits) {
        int vp = visits->Col("place_id"), vf = visits->Col("from_visit"), vt = visits->Col("visit_type");
        db.Scan(*visits, [&](int64_t rowid, Row& r) {
            V v{At(r, vp).AsInt(), At(r, vf).AsInt(), At(r, vt).AsInt()};
            vis[rowid] = v;
            if (v.type == 7 && byPlace.count(v.place) && v.from) dlFrom[v.place] = v.from;
        });
    }
    std::unordered_set<int64_t> wantPlaces;
    for (auto& kv : byPlace) wantPlaces.insert(kv.first);
    std::unordered_map<int64_t, int64_t> refPlace;
    for (auto& kv : dlFrom) {
        auto it = vis.find(kv.second);
        if (it != vis.end()) { refPlace[kv.first] = it->second.place; wantPlaces.insert(it->second.place); }
    }
    std::unordered_map<int64_t, std::string> urls;
    int pu = places->Col("url");
    db.Scan(*places, [&](int64_t rowid, Row& r) { if (wantPlaces.count(rowid)) urls[rowid] = At(r, pu).s; });

    for (auto& kv : byPlace) {
        const Ff& f = kv.second;
        if (f.dest.empty()) continue;
        Download d;
        d.kind = 1;
        d.url = urls[kv.first];
        if (!d.url.empty()) d.chain.push_back(d.url);
        d.targetPath = FileUriToPath(f.dest);
        if (f.added > 0) d.start = (f.added + kEpochDiffUs) * 10;
        auto rp = refPlace.find(kv.first);
        if (rp != refPlace.end()) { d.referrer = urls[rp->second]; d.tabUrl = d.referrer; }
        int64_t v;
        if (JsonNum(f.meta, "state", v)) { d.state = (int)v; d.stateText = FirefoxState((int)v); }
        if (JsonNum(f.meta, "deleted", v) && v) d.stateText += d.stateText.empty() ? "File deleted" : " (file deleted)";
        res.push_back(std::move(d));
    }
    return res;
}
