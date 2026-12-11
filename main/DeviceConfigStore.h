#pragma once
// Retained device configs (espresense/settings/<id>/config), packed into one fixed buffer.
//
// Every node gets every config in the deployment on each (re)connect, about 50 in one second
// for a mid-sized house. Holding them as three std::strings each in a growing vector cost
// ~7 KB and churned the heap during that burst. Here each config is one packed record in a
// buffer sized once at build time: nothing is allocated when a config is added, replaced,
// replayed unchanged or deleted, and a full buffer refuses the new config instead of growing.
//
// Record: 7-byte header, then the id (minus its prefix), the alias (minus its prefix), the name.
//   [0] id length  [1] alias length  [2] name length  (bytes stored, after the prefix)
//   [3] id prefix code (low nibble), alias prefix code (high nibble)
//   [4..5] rssi@1m, little-endian int16
//   [6] bit 0: connect allowed; bit 1: pending (the caller hasn't applied it yet, see setPending)
// The prefix codes cut the common id stems (each node's own iBeacon id is 45 bytes of
// "iBeacon:e5ca1ade-..." before its major and minor).
//
// Not thread safe: the caller holds its own lock.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

class DeviceConfigStore {
   public:
    // Longest id, alias or name accepted, in bytes. The longest id in practice is an iBeacon
    // with five-digit major and minor: 56.
    static constexpr size_t kMaxField = 95;
    static constexpr size_t kHeader = 7;

    struct Fields {
        std::string_view id, alias, name;
        int16_t calRssi;
        bool allowConnect;
    };

    enum class Put : uint8_t {
        Unchanged,  // the same config was already stored; nothing written
        Pending,    // the same, but marked pending (setPending): the caller should apply it again
        Added,
        Replaced,
        Full,     // no room; nothing changed
        TooLong,  // a field is over kMaxField or the id is empty; nothing changed
    };

    DeviceConfigStore(uint8_t* buffer, size_t capacity) : buf_(buffer), cap_(capacity) {}

    // A read-only view of records copied out with copyTo(), for listing them without the lock.
    DeviceConfigStore(uint8_t* buffer, size_t used, uint16_t count) : buf_(buffer), cap_(used), used_(used), count_(count) {}

    // Copies every record into dst (at least used() bytes); returns the bytes copied.
    size_t copyTo(uint8_t* dst, size_t dstSize) const {
        if (dstSize < used_) return 0;
        std::memcpy(dst, buf_, used_);
        return used_;
    }

    size_t count() const { return count_; }
    size_t used() const { return used_; }
    size_t capacity() const { return cap_; }

    // Bytes a config takes in the buffer.
    static size_t recordSize(const Fields& f) {
        return kHeader + (f.id.size() - prefix(code(f.id)).size()) + (f.alias.size() - prefix(code(f.alias)).size()) + f.name.size();
    }

    static bool fits(const Fields& f) { return !f.id.empty() && f.id.size() <= kMaxField && f.alias.size() <= kMaxField && f.name.size() <= kMaxField; }

    // Another id holding the same alias is replaced by this one: it's erased in the same step,
    // and its id copied into takenId (kMaxField + 1 bytes, NUL-terminated; empty if none) for the
    // caller to delete from the broker. Aliases stay unique, so there's at most one. The fit is
    // checked first, counting that record's bytes as freed: Full changes nothing.
    Put put(const Fields& f, char* takenId = nullptr) {
        if (takenId) takenId[0] = 0;
        if (!fits(f)) return Put::TooLong;
        size_t const size = recordSize(f);
        size_t at = find(f.id);
        if (at != npos && sizeAt(at) == size && same(at, f)) return buf_[at + 6] & kPending ? Put::Pending : Put::Unchanged;

        size_t owner = npos;
        if (!f.alias.empty())
            for (size_t o = 0; o < used_; o += sizeAt(o))
                if (o != at && fieldEquals(o, Field::Alias, f.alias)) {
                    owner = o;
                    break;
                }
        size_t const old = at != npos ? sizeAt(at) : 0;
        size_t const freed = owner != npos ? sizeAt(owner) : 0;
        if (used_ - old - freed + size > cap_) return Put::Full;
        if (at == npos && owner == npos && count_ == UINT16_MAX) return Put::Full;
        if (owner != npos) {
            char id[kMaxField + 1];
            size_t const n = copyField(owner, Field::Id, id);
            if (takenId) {
                std::memcpy(takenId, id, n);
                takenId[n] = 0;
            }
            erase(std::string_view(id, n));
            at = find(f.id);
        }

        if (at != npos) {
            size_t const cur = sizeAt(at);
            // Resize in place, so the order (and /json/configs) stays as it was.
            std::memmove(buf_ + at + size, buf_ + at + cur, used_ - at - cur);
            used_ = used_ - cur + size;
            write(at, f);
            return Put::Replaced;
        }
        if (used_ + size > cap_ || count_ == UINT16_MAX) return Put::Full;
        write(used_, f);
        used_ += size;
        ++count_;
        return Put::Added;
    }

    // Marks a stored config as not yet applied, so a replay of it returns Pending instead of
    // Unchanged. A replace clears the mark.
    bool setPending(std::string_view id, bool pending) {
        size_t const at = find(id);
        if (at == npos) return false;
        buf_[at + 6] = static_cast<uint8_t>(pending ? buf_[at + 6] | kPending : buf_[at + 6] & ~kPending);
        return true;
    }

    bool erase(std::string_view id) {
        size_t const at = find(id);
        if (at == npos) return false;
        size_t const size = sizeAt(at);
        std::memmove(buf_ + at, buf_ + at + size, used_ - at - size);
        used_ -= size;
        --count_;
        return true;
    }

    // Out needs std::string-like id, alias, name and calRssi, allowConnect members.
    template <class Out>
    bool find(std::string_view id, Out& out) const {
        size_t const at = find(id);
        if (at == npos) return false;
        read(at, out);
        return true;
    }

    template <class Out>
    bool findByAlias(std::string_view alias, Out& out) const {
        if (alias.empty()) return false;
        for (size_t at = 0; at < used_; at += sizeAt(at))
            if (fieldEquals(at, Field::Alias, alias)) {
                read(at, out);
                return true;
            }
        return false;
    }

    template <class Out>
    bool at(size_t index, Out& out) const {
        size_t at = 0;
        for (size_t i = 0; at < used_; at += sizeAt(at), ++i)
            if (i == index) {
                read(at, out);
                return true;
            }
        return false;
    }

   private:
    static constexpr size_t npos = static_cast<size_t>(-1);
    static constexpr uint8_t kPending = 2;
    enum class Field : uint8_t { Id, Alias, Name };

    // Code 0 is "no prefix"; at most 15 entries (a nibble). Longest match wins.
    static std::string_view prefix(uint8_t code) {
        static constexpr std::string_view table[] = {
            "",
            "iBeacon:e5ca1ade-f007-ba11-0000-000000000000-",  // every node's own beacon
            "iBeacon:",
            "irk:",
            "tile:",
            "node:",
            "name:",
        };
        return code < sizeof(table) / sizeof(table[0]) ? table[code] : std::string_view();
    }

    static uint8_t code(std::string_view s) {
        uint8_t best = 0;
        for (uint8_t c = 1; c < 16; ++c) {
            auto p = prefix(c);
            if (p.empty()) break;
            if (p.size() > prefix(best).size() && s.substr(0, p.size()) == p) best = c;
        }
        return best;
    }

    size_t sizeAt(size_t at) const { return kHeader + buf_[at] + buf_[at + 1] + buf_[at + 2]; }

    uint8_t codeOf(size_t at, Field f) const {
        if (f == Field::Id) return buf_[at + 3] & 0x0f;
        if (f == Field::Alias) return buf_[at + 3] >> 4;
        return 0;
    }

    // Stored bytes of a field (after its prefix).
    std::string_view rest(size_t at, Field f) const {
        size_t off = at + kHeader;
        if (f != Field::Id) off += buf_[at];
        if (f == Field::Name) off += buf_[at + 1];
        return std::string_view(reinterpret_cast<const char*>(buf_ + off), buf_[at + static_cast<size_t>(f)]);
    }

    bool fieldEquals(size_t at, Field f, std::string_view s) const {
        auto p = prefix(codeOf(at, f));
        auto r = rest(at, f);
        return s.size() == p.size() + r.size() && s.substr(0, p.size()) == p && s.substr(p.size()) == r;
    }

    size_t copyField(size_t at, Field f, char* out) const {
        auto p = prefix(codeOf(at, f));
        auto r = rest(at, f);
        std::memcpy(out, p.data(), p.size());
        std::memcpy(out + p.size(), r.data(), r.size());
        return p.size() + r.size();
    }

    size_t find(std::string_view id) const {
        for (size_t at = 0; at < used_; at += sizeAt(at))
            if (fieldEquals(at, Field::Id, id)) return at;
        return npos;
    }

    int16_t rssiAt(size_t at) const { return static_cast<int16_t>(buf_[at + 4] | (buf_[at + 5] << 8)); }

    bool same(size_t at, const Fields& f) const {
        return rssiAt(at) == f.calRssi && (buf_[at + 6] & 1) == (f.allowConnect ? 1 : 0) && fieldEquals(at, Field::Alias, f.alias) && fieldEquals(at, Field::Name, f.name);
    }

    void write(size_t at, const Fields& f) {
        uint8_t const idCode = code(f.id), aliasCode = code(f.alias);
        auto id = f.id.substr(prefix(idCode).size());
        auto alias = f.alias.substr(prefix(aliasCode).size());
        uint8_t* p = buf_ + at;
        p[0] = static_cast<uint8_t>(id.size());
        p[1] = static_cast<uint8_t>(alias.size());
        p[2] = static_cast<uint8_t>(f.name.size());
        p[3] = static_cast<uint8_t>(idCode | (aliasCode << 4));
        p[4] = static_cast<uint8_t>(static_cast<uint16_t>(f.calRssi) & 0xff);
        p[5] = static_cast<uint8_t>(static_cast<uint16_t>(f.calRssi) >> 8);
        p[6] = f.allowConnect ? 1 : 0;
        p += kHeader;
        std::memcpy(p, id.data(), id.size());
        p += id.size();
        std::memcpy(p, alias.data(), alias.size());
        p += alias.size();
        std::memcpy(p, f.name.data(), f.name.size());
    }

    template <class Out>
    void read(size_t at, Out& out) const {
        out.id.assign(prefix(codeOf(at, Field::Id)).data(), prefix(codeOf(at, Field::Id)).size());
        auto r = rest(at, Field::Id);
        out.id.append(r.data(), r.size());
        out.alias.assign(prefix(codeOf(at, Field::Alias)).data(), prefix(codeOf(at, Field::Alias)).size());
        r = rest(at, Field::Alias);
        out.alias.append(r.data(), r.size());
        r = rest(at, Field::Name);
        out.name.assign(r.data(), r.size());
        out.calRssi = rssiAt(at);
        out.allowConnect = buf_[at + 6] & 1;
    }

    uint8_t* buf_;
    size_t cap_;
    size_t used_ = 0;
    uint16_t count_ = 0;
};
