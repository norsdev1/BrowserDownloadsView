// Read-only SQLite file reader written from the file format spec.
// Reads table b-trees straight from bytes so locked browser databases can be read from a raw copy.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sq {

struct Value {
    int type = 0;  // 0 null, 1 int, 2 float, 3 text, 4 blob
    int64_t i = 0;
    double f = 0;
    std::string s;
    int64_t AsInt() const {
        if (type == 1) return i;
        if (type == 2) return (int64_t)f;
        if (type == 3) return strtoll(s.c_str(), nullptr, 10);
        return 0;
    }
};
using Row = std::vector<Value>;

inline uint32_t Be16(const uint8_t* p) { return (uint32_t(p[0]) << 8) | p[1]; }
inline uint32_t Be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

// Returns bytes used (1..9), or 0 if it runs past end.
inline int Varint(const uint8_t* p, const uint8_t* end, uint64_t& v) {
    v = 0;
    for (int n = 0; n < 9; n++) {
        if (p + n >= end) return 0;
        if (n == 8) { v = (v << 8) | p[n]; return 9; }
        v = (v << 7) | (p[n] & 0x7f);
        if (!(p[n] & 0x80)) return n + 1;
    }
    return 0;
}

inline int64_t SerialSize(uint64_t t) {
    static const int sz[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0, -1, -1};
    if (t < 12) return sz[t];
    return (int64_t)((t - 12) / 2);
}

// Parses one record. On success *used = header + body length.
inline bool ParseRecord(const uint8_t* p, size_t len, Row& out, size_t* used = nullptr) {
    const uint8_t* end = p + len;
    uint64_t hsz;
    int n = Varint(p, end, hsz);
    if (!n || hsz < (uint64_t)n || hsz > len) return false;
    std::vector<uint64_t> types;
    const uint8_t* h = p + n;
    const uint8_t* hend = p + hsz;
    while (h < hend) {
        uint64_t t;
        int k = Varint(h, hend, t);
        if (!k || t == 10 || t == 11) return false;
        types.push_back(t);
        h += k;
    }
    const uint8_t* b = hend;
    out.assign(types.size(), Value());
    for (size_t c = 0; c < types.size(); c++) {
        uint64_t t = types[c];
        int64_t sz = SerialSize(t);
        if (sz < 0 || sz > end - b) return false;
        Value& v = out[c];
        if (t == 0) {
        } else if (t <= 6) {
            int64_t x = (int8_t)b[0];  // sign-extend from the first byte
            for (int64_t q = 1; q < sz; q++) x = (int64_t)(((uint64_t)x << 8) | b[q]);
            v.type = 1; v.i = x;
        } else if (t == 7) {
            uint64_t x = 0;
            for (int q = 0; q < 8; q++) x = (x << 8) | b[q];
            memcpy(&v.f, &x, 8); v.type = 2;
        } else if (t == 8 || t == 9) {
            v.type = 1; v.i = (t == 9);
        } else {
            v.type = (t & 1) ? 3 : 4;
            v.s.assign((const char*)b, (size_t)sz);
        }
        b += sz;
    }
    if (used) *used = (size_t)(b - p);
    return true;
}

inline bool IEq(const std::string& a, const char* b) {
    size_t n = strlen(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

struct Table {
    std::string name, sql;
    uint32_t root = 0;
    std::vector<std::string> cols;
    int ipk = -1;  // column that aliases the rowid (stored as NULL in records)
    int Col(const char* n) const {
        for (size_t i = 0; i < cols.size(); i++) if (IEq(cols[i], n)) return (int)i;
        return -1;
    }
};

// Pulls column names (and the INTEGER PRIMARY KEY column) out of a CREATE TABLE statement.
inline void ParseColumns(Table& t) {
    const std::string& s = t.sql;
    size_t a = s.find('('), z = s.rfind(')');
    if (a == std::string::npos || z == std::string::npos || z <= a) return;
    std::vector<std::string> parts;
    int depth = 0;
    std::string cur;
    char quote = 0;
    for (size_t i = a + 1; i < z; i++) {
        char c = s[i];
        if (quote) { cur += c; if (c == quote) quote = 0; continue; }
        if (c == '"' || c == '\'' || c == '`' || c == '[') { quote = (c == '[') ? ']' : c; cur += c; continue; }
        if (c == '(') depth++;
        if (c == ')') depth--;
        if (c == ',' && depth == 0) { parts.push_back(cur); cur.clear(); continue; }
        cur += c;
    }
    parts.push_back(cur);
    for (auto& p : parts) {
        size_t i = p.find_first_not_of(" \t\r\n");
        if (i == std::string::npos) continue;
        std::string name, rest;
        char q = p[i];
        if (q == '"' || q == '`' || q == '[' || q == '\'') {
            char e = (q == '[') ? ']' : q;
            size_t j = p.find(e, i + 1);
            if (j == std::string::npos) j = p.size();
            name = p.substr(i + 1, j - i - 1);
            rest = j < p.size() ? p.substr(j + 1) : "";
        } else {
            size_t j = p.find_first_of(" \t\r\n", i);
            if (j == std::string::npos) j = p.size();
            name = p.substr(i, j - i);
            rest = p.substr(j);
        }
        if (IEq(name, "PRIMARY") || IEq(name, "UNIQUE") || IEq(name, "CHECK") || IEq(name, "FOREIGN") || IEq(name, "CONSTRAINT"))
            continue;
        std::string up;
        for (char c : rest) up += (char)toupper((unsigned char)c);
        if (up.find("INTEGER") != std::string::npos && up.find("PRIMARY KEY") != std::string::npos &&
            up.find_first_not_of(" \t\r\n") == up.find("INTEGER"))
            t.ipk = (int)t.cols.size();
        t.cols.push_back(name);
    }
}

class Db {
public:
    std::string err;
    std::vector<Table> tables;

    // data = main file bytes; wal = optional "-wal" file bytes (committed frames are applied).
    bool Open(std::string data, std::string wal = std::string()) {
        data_ = std::move(data);
        wal_ = std::move(wal);
        if (data_.size() < 100 || memcmp(data_.data(), "SQLite format 3", 16) != 0) { err = "not a SQLite database"; return false; }
        const uint8_t* h = (const uint8_t*)data_.data();
        pageSize_ = Be16(h + 16);
        if (pageSize_ == 1) pageSize_ = 65536;
        if (pageSize_ < 512 || (pageSize_ & (pageSize_ - 1))) { err = "bad page size"; return false; }
        usable_ = pageSize_ - h[20];
        if (Be32(h + 56) > 1) { err = "UTF-16 databases are not supported"; return false; }
        ApplyWal();
        Table master;
        master.root = 1;
        master.cols = {"type", "name", "tbl_name", "rootpage", "sql"};
        Scan(master, [&](int64_t, Row& r) {
            if (r.size() < 5 || r[0].s != "table") return;
            Table t;
            t.name = r[1].s;
            t.root = (uint32_t)r[3].AsInt();
            t.sql = r[4].s;
            ParseColumns(t);
            tables.push_back(t);
        });
        if (tables.empty()) { err = "no tables found"; return false; }
        return true;
    }

    const Table* Find(const char* name) const {
        for (auto& t : tables) if (IEq(t.name, name)) return &t;
        return nullptr;
    }

    // Walks a rowid table. The rowid is copied into the INTEGER PRIMARY KEY column.
    void Scan(const Table& t, const std::function<void(int64_t, Row&)>& fn) {
        std::unordered_set<uint32_t> seen;
        Walk(t.root, t.ipk, fn, seen, 0);
    }

    const std::string& Bytes() const { return data_; }

private:
    std::string data_, wal_;
    uint32_t pageSize_ = 0, usable_ = 0;
    std::unordered_map<uint32_t, const uint8_t*> walPages_;

    void ApplyWal() {
        if (wal_.size() < 32) return;
        const uint8_t* w = (const uint8_t*)wal_.data();
        uint32_t magic = Be32(w);
        if ((magic & 0xFFFFFFFE) != 0x377f0682 || Be32(w + 8) != pageSize_) return;
        uint32_t s1 = Be32(w + 16), s2 = Be32(w + 20);
        std::unordered_map<uint32_t, const uint8_t*> pending;
        // shortcut: frame checksums are not verified, only salts + commit markers; enough to drop stale frames.
        for (size_t off = 32; off + 24 + pageSize_ <= wal_.size(); off += 24 + pageSize_) {
            const uint8_t* f = w + off;
            if (Be32(f + 8) != s1 || Be32(f + 12) != s2) break;
            pending[Be32(f)] = f + 24;
            if (Be32(f + 4)) {
                for (auto& kv : pending) walPages_[kv.first] = kv.second;
                pending.clear();
            }
        }
    }

    const uint8_t* Page(uint32_t n) const {
        if (n == 0) return nullptr;
        auto it = walPages_.find(n);
        if (it != walPages_.end()) return it->second;
        uint64_t off = (uint64_t)(n - 1) * pageSize_;
        if (off + pageSize_ > data_.size()) return nullptr;
        return (const uint8_t*)data_.data() + off;
    }

    bool Payload(const uint8_t* cell, const uint8_t* pageEnd, uint64_t total, std::string& out) const {
        uint64_t X = usable_ - 35;
        if (total <= X) {
            if (cell + total > pageEnd) return false;
            out.assign((const char*)cell, (size_t)total);
            return true;
        }
        uint64_t M = ((usable_ - 12) * 32 / 255) - 23;
        uint64_t K = M + ((total - M) % (usable_ - 4));
        uint64_t local = K <= X ? K : M;
        if (cell + local + 4 > pageEnd) return false;
        out.assign((const char*)cell, (size_t)local);
        uint32_t next = Be32(cell + local);
        std::unordered_set<uint32_t> seen;
        while (out.size() < total && next && seen.insert(next).second) {
            const uint8_t* p = Page(next);
            if (!p) return false;
            size_t take = (size_t)std::min<uint64_t>(usable_ - 4, total - out.size());
            out.append((const char*)p + 4, take);
            next = Be32(p);
        }
        return out.size() == total;
    }

    void Walk(uint32_t pg, int ipk, const std::function<void(int64_t, Row&)>& fn, std::unordered_set<uint32_t>& seen, int depth) {
        if (depth > 40 || !seen.insert(pg).second) return;
        const uint8_t* p = Page(pg);
        if (!p) return;
        const uint8_t* hdr = p + (pg == 1 ? 100 : 0);
        const uint8_t* end = p + usable_;
        uint8_t type = hdr[0];
        uint32_t cells = Be16(hdr + 3);
        if (type == 0x05) {
            const uint8_t* ptrs = hdr + 12;
            for (uint32_t i = 0; i < cells && ptrs + 2 * i + 2 <= end; i++) {
                uint32_t off = Be16(ptrs + 2 * i);
                if (off + 4 > usable_) continue;
                Walk(Be32(p + off), ipk, fn, seen, depth + 1);
            }
            Walk(Be32(hdr + 8), ipk, fn, seen, depth + 1);
        } else if (type == 0x0D) {
            const uint8_t* ptrs = hdr + 8;
            for (uint32_t i = 0; i < cells && ptrs + 2 * i + 2 <= end; i++) {
                uint32_t off = Be16(ptrs + 2 * i);
                if (off >= usable_) continue;
                const uint8_t* c = p + off;
                uint64_t plen, rowid;
                int a = Varint(c, end, plen);
                if (!a) continue;
                int b = Varint(c + a, end, rowid);
                if (!b) continue;
                std::string pl;
                if (!Payload(c + a + b, end, plen, pl)) continue;
                Row r;
                if (!ParseRecord((const uint8_t*)pl.data(), pl.size(), r)) continue;
                if (ipk >= 0) {
                    if ((int)r.size() <= ipk) r.resize(ipk + 1);
                    r[ipk].type = 1;
                    r[ipk].i = (int64_t)rowid;
                }
                fn((int64_t)rowid, r);
            }
        }
    }
};

}  // namespace sq
