// Matching Outfits: when you change into a saved outfit, the other lead (Jason or Lucia), if they are with you,
// changes into THEIR saved outfit of the same name.  MIT License, see LICENSE.
//
// How it works
//   - Each lead has 10 wardrobe slots, and each slot has an id (SLOT_ID below).
//   - PERSCHAR::_GET_ACTIVE_PERSCHAR_OUTFIT_HASH gives the id of the slot a lead has on; a change of it is a "swap".
//     That is how a car's trunk does it. A wardrobe marks the lead as wearing a "current outfit" instead, so then the
//     clothes themselves are compared with the saved outfits.
//   - The game keeps a table for each lead with every slot's name (a text label and a number). It is found in memory
//     once, by its shape, and read again at every swap, so new names count at once. Only read, never written.
//   - PERSCHAR::_GET_HANDLE_OF_PERSCHAR_OUTFIT gives the clothes stored for a lead and an id. A stored outfit
//     holds clothes only, and putting a look on a ped replaces everything, so the partner's own body (head, skin, hair)
//     is added to the clothes first. If the game gives no stored clothes, a copy taken while that lead was played in the outfit is used.
//
// All natives run in scriptMain. Menu callbacks only set flags.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "kerosene_addon.h"
#include "natives.h"

#define MOD_ID "matchingoutfits.partner"
#define MOD_NAME "Matching Outfits"
#define MOD_VERSION "0.5.0"

namespace {

// ---------- small helpers ----------
constexpr uint32_t joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; s++) {
        const char c = (*s >= 'A' && *s <= 'Z') ? static_cast<char>(*s + 32) : *s;
        h += static_cast<uint8_t>(c), h += h << 10, h ^= h >> 6;
    }
    h += h << 3, h ^= h >> 11;
    return h + (h << 15);
}
static_assert(joaat("player_jason") == 0x072B3FF4, "joaat");
constexpr int SLOTS = 10;
struct Lead {
    const char* name;
    uint32_t hash;  // persistent character
};
constexpr Lead LEADS[2] = {{"Jason", 0x072B3FF4}, {"Lucia", 0xD058819F}};

// The slots' ids as seen in game, and where each stood in a lead's name table, counted from the table's first entry.
constexpr uint32_t SLOT_ID[SLOTS + 1] = {0, 0xE251A9C6, 0xFD375F91, 0xFEFD631D, 0x9C0B9D3B, 0x9DC7A0B3,
                                         0xB8A05664, 0xCA6379EA, 0x880274E1, 0x563E915A, 0x6D89BEDC};
constexpr uint32_t SLOT_AT[SLOTS + 1] = {0, 0x19, 0x1D, 0x1E, 0x11, 0x13, 0x16, 0x17, 0x0F, 0x08, 0x0C};
constexpr uint32_t TABLE_START[2] = {0, 0x21};  // Jason's entries are numbered from 0, Lucia's from 0x21
constexpr uint32_t TABLE_ROWS = 0x1F;           // story outfits included
int slotOf(uint32_t id) {  // 1 to 10, or 0 when it isn't a saved outfit
    for (int s = 1; s <= SLOTS; s++)
        if (SLOT_ID[s] == id) return s;
    return 0;
}

HMODULE g_module;
const KeroseneApiV1* volatile g_kero;
std::string g_dir;  // where the .asi is, with a trailing backslash
volatile bool g_enabled, g_wantMatch, g_wantUndo, g_undoPressed, g_wantReload;
volatile bool g_notify = true;  // messages about matches that happen by themselves
volatile int g_showSlot[2];  // for the menu's status row
volatile bool g_showWith;

void say(const char* fmt, ...) {  // ViceHook.log / vise.log, and MatchingOutfits.log beside the mod
    char t[700];
    va_list a;
    va_start(a, fmt);
    vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    logLine((std::string("[MatchingOutfits] ") + t).c_str());
    if (FILE* f = fopen((g_dir + "MatchingOutfits.log").c_str(), "a")) {
        SYSTEMTIME n;
        GetLocalTime(&n);
        fprintf(f, "%02d:%02d:%02d %s\n", n.wHour, n.wMinute, n.wSecond, t);
        fclose(f);
    }
}
void toast(const std::string& t) {
    const KeroseneApiV1* k = g_kero;
    if (k) k->notify(k->context, t.c_str());
    else showNotification(t.c_str());
}

// ---------- settings and names ----------
struct Pair { int jason, lucia; };
struct Settings {
    std::string names[2][SLOTS + 1];  // only used when the game's own names can't be read
    std::vector<Pair> pairs;
    float distance = 30.0f;
    bool enabled = false, pauseInMissions = true, notify = true;
} g_set;
FILETIME g_iniTime{};

const char* const DEFAULT_INI =
    "; Matching Outfits. Saved changes are picked up within two seconds.\n"
    "\n"
    "[Settings]\n"
    "; Only used without the Kerosene menu; with it, use the switch on the mod's page.\n"
    "Enabled=0\n"
    "; How close the other lead must be, in metres.\n"
    "MaxDistance=30\n"
    "; 1 = never change clothes while a mission is running.\n"
    "PauseInMissions=1\n"
    "; 1 = show a message when a match is made or missing. Also only used without the Kerosene menu.\n"
    "Notify=1\n"
    "\n"
    "; Outfits with the same name match by themselves. To match two with different names, write their slots here,\n"
    "; Jason's = Lucia's, one pair a line. MatchingOutfits.log lists each outfit's slot number. For example: 3=2\n"
    "[Pairs]\n";

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
bool same(const std::string& a, const std::string& b) { return !a.empty() && _stricmp(a.c_str(), b.c_str()) == 0; }

bool iniTime(FILETIME& t) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA((g_dir + "MatchingOutfits.ini").c_str(), GetFileExInfoStandard, &d)) return false;
    t = d.ftLastWriteTime;
    return true;
}
void loadIni(bool first) {
    const std::string path = g_dir + "MatchingOutfits.ini";
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        if (!first) return;  // deleted or being saved: keep what we have
        if (FILE* n = fopen(path.c_str(), "wb")) fputs(DEFAULT_INI, n), fclose(n);
        f = fopen(path.c_str(), "rb");
        if (!f) return say("can't read or make MatchingOutfits.ini");
    }
    Settings s;
    std::string section;
    char line[512];
    bool start = true;
    while (fgets(line, sizeof line, f)) {
        std::string t = line;
        if (start && t.compare(0, 3, "\xEF\xBB\xBF") == 0) t.erase(0, 3);  // Notepad's UTF-8 mark
        start = false;
        t = trim(t);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t[0] == '[') {
            section = trim(t.substr(1, t.find(']') - 1));
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(t.substr(0, eq)), value = trim(t.substr(eq + 1));
        for (int w = 0; w < 2; w++) {
            const int slot = atoi(key.c_str());
            if (same(section, LEADS[w].name) && slot >= 1 && slot <= SLOTS) s.names[w][slot] = value;
        }
        if (same(section, "Pairs")) {
            const Pair p{atoi(key.c_str()), atoi(value.c_str())};
            if (p.jason >= 1 && p.jason <= SLOTS && p.lucia >= 1 && p.lucia <= SLOTS) s.pairs.push_back(p);
        }
        if (same(section, "Settings")) {
            if (same(key, "Enabled")) s.enabled = atoi(value.c_str()) != 0;
            if (same(key, "Notify")) s.notify = atoi(value.c_str()) != 0;
            if (same(key, "PauseInMissions")) s.pauseInMissions = atoi(value.c_str()) != 0;
            if (same(key, "MaxDistance")) {
                const float d = static_cast<float>(atof(value.c_str()));
                if (d >= 1.0f && d <= 500.0f) s.distance = d;
            }
        }
    }
    fclose(f);
    iniTime(g_iniTime);
    g_set = s;
    if (!g_kero) g_enabled = s.enabled, g_notify = s.notify;
    say("settings: within %.0f m, %d pair(s) of your own", s.distance, static_cast<int>(s.pairs.size()));
}

// ---------- the game's names ----------
// A table entry is 16 bytes: outfit id, a number, the name's text label, and a counter (1 is shown as "2", as in
// "Leonida Man 2"). Label 0: nothing is saved in the slot. The number is the stored outfit's handle: 0x00010000 + the
// entry's place at first, but deleting or saving an outfit can change it. So one slot's number proves nothing; most of the
// table's entries, story outfits included, must have a number of that lead's.
struct Entry { uint32_t id, number, label, count; };
const uint8_t* g_table[2];      // each lead's first entry, null while not known
Entry g_was[2][SLOTS + 1];      // each slot's entry as last read, to log what saving and deleting does

bool readTable(int who, const uint8_t* at, Entry (&out)[SLOTS + 1]) {  // false when it isn't that lead's table
    Entry rows[TABLE_ROWS];
    if (!at || !memRead(at, rows, sizeof rows)) return false;
    uint32_t own = 0;
    int slots = 0;
    for (Entry& e : out) e = Entry{};
    for (const Entry& e : rows) {
        const uint32_t n = e.number & 0xFFFF;
        own += e.id && n >= TABLE_START[who] && n < TABLE_START[who] + TABLE_ROWS;
        if (const int s = slotOf(e.id)) slots += !out[s].id, out[s] = e;
    }
    return own * 2 > TABLE_ROWS && slots >= SLOTS - 2;
}
bool readEntry(int who, int slot, Entry& e) {  // false when the names aren't known
    Entry now[SLOTS + 1];
    if (!readTable(who, g_table[who], now)) {
        g_table[who] = nullptr;  // the game moved it
        return false;
    }
    for (int s = 1; s <= SLOTS; s++) {
        Entry& was = g_was[who][s];
        if (was.id && (was.number != now[s].number || was.label != now[s].label || was.count != now[s].count))
            say("%s's slot %d was saved or deleted: number %08X -> %08X, name %08X/%u -> %08X/%u", LEADS[who].name, s,
                was.number, now[s].number, was.label, was.count, now[s].label, now[s].count);
        was = now[s];
    }
    e = now[slot];
    return true;
}

class Finder {  // looks for both tables, a few milliseconds a frame
public:
    bool busy() const { return m_on; }
    void start(bool afresh) {  // afresh: a save was loaded, so forget what is known
        m_on = true, m_at = nullptr, m_end = nullptr, m_read = 0, m_began = GetTickCount64();
        if (afresh) g_table[0] = g_table[1] = nullptr, memset(g_was, 0, sizeof g_was);
    }
    void stop() { m_on = false; }
    void step() {
        if (!m_on) return;
        LARGE_INTEGER hz, t0, t1;
        QueryPerformanceFrequency(&hz), QueryPerformanceCounter(&t0);
        do {
            if (m_at >= m_end && !region()) return finish();
            const size_t left = static_cast<size_t>(m_end - m_at), n = left < sizeof m_buf ? left : sizeof m_buf;
            if (!own(m_at, n) && memRead(m_at, m_buf, n)) look(n / 4), m_read += n;
            if (g_table[0] && g_table[1]) return finish();
            m_at += left > CHUNK ? CHUNK : left;
            QueryPerformanceCounter(&t1);
        } while ((t1.QuadPart - t0.QuadPart) * 1000 < hz.QuadPart * 3);
    }

private:
    static constexpr size_t CHUNK = 256 * 1024, TAIL = 1024;
    bool region() {
        MEMORY_BASIC_INFORMATION m;
        while (VirtualQuery(m_end, &m, sizeof m)) {
            const uint8_t* base = static_cast<const uint8_t*>(m.BaseAddress);
            if (base + m.RegionSize <= m_end) return false;
            m_end = base + m.RegionSize;
            if (m.State == MEM_COMMIT && m.Type != MEM_IMAGE && m.Protect == PAGE_READWRITE) return m_at = base, true;
        }
        return false;
    }
    bool own(const uint8_t* a, size_t n) const {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(m_buf);
        return a < b + sizeof m_buf && b < a + n;
    }
    void look(size_t words) {
        for (size_t i = 0; i + 8 <= words; i++) {
            if (m_buf[i] != SLOT_ID[2] || m_buf[i + 4] != SLOT_ID[3]) continue;  // slots 2 and 3 are neighbours in it
            const uint8_t* const at = m_at + i * 4 - 16 * SLOT_AT[2];
            for (int w = 0; w < 2; w++) {
                Entry e[SLOTS + 1];
                if (g_table[w] || !readTable(w, at, e)) continue;
                if (std::any_of(e, e + SLOTS + 1, [](const Entry& x) { return x.label != 0; })) g_table[w] = at;
            }
        }
    }
    void finish() {
        m_on = false;
        say("the game's outfit names: Jason %s, Lucia %s (%llu MB read in %llu s)", g_table[0] ? "found" : "NOT found", g_table[1] ? "found" : "NOT found",
            static_cast<unsigned long long>(m_read >> 20), static_cast<unsigned long long>((GetTickCount64() - m_began) / 1000));
    }
    bool m_on = false;
    const uint8_t *m_at = nullptr, *m_end = nullptr;
    uint64_t m_read = 0;
    ULONGLONG m_began = 0;
    uint32_t m_buf[(CHUNK + TAIL) / 4];
} g_finder;

std::string nameOf(int who, int slot) {  // "" when nothing is saved there, or it isn't known
    Entry e{};
    if (!readEntry(who, slot, e)) return g_set.names[who][slot];
    if (!e.label) return "";
    char t[128] = {};
    if (textLabelGet(e.label, t, sizeof t) <= 0) snprintf(t, sizeof t, "outfit %08X", e.label);
    return e.count ? std::string(t) + " " + std::to_string(e.count + 1) : std::string(t);
}
std::string label(int who, int slot) {
    const std::string n = nameOf(who, slot);
    return n.empty() ? "saved outfit " + std::to_string(slot) : "\"" + n + "\"";
}

// ---------- the game ----------
uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
// Which outfit a lead has on. The meaning of the flag isn't documented, so both answers are watched.
uint32_t activeOutfit(int who, bool flag) { return low(vh::invoke<uint64_t>(0x191BF9A5317725A0ull, LEADS[who].hash, flag)); }
// The clothes stored for a lead and an outfit id. The game owns them: never release this handle.
uint32_t storedClothes(int who, uint32_t id) { return low(vh::invoke<uint64_t>(0x0E21C2761D0FB0EBull, LEADS[who].hash, id)); }
bool isClothes(uint32_t c) { return c && (c & 0xFFFF) != 0xFFFF; }
uint32_t g_copy[2][SLOTS + 1];  // our own copies, for a game that gives no stored clothes: released by us
uint32_t clothesOfSlot(int who, int slot) {
    const uint32_t c = storedClothes(who, SLOT_ID[slot]);
    return isClothes(c) ? c : g_copy[who][slot];
}
void keepCopy(Ped me, int who, int slot) {
    if (isClothes(storedClothes(who, SLOT_ID[slot]))) return;
    if (g_copy[who][slot]) outfitRelease(g_copy[who][slot]);
    g_copy[who][slot] = outfitSave(me);
    say("the game gives no stored clothes for %s slot %d: copy taken from what you wear, %08X", LEADS[who].name, slot, g_copy[who][slot]);
}

int whoIs(Ped p) {
    if (!p.valid() || !ENTITY::DOES_ENTITY_EXIST(p)) return -1;
    const Entity c = PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX(p);
    const uint32_t h = c.valid() ? static_cast<uint32_t>(PERSCHAR::VI_GET_PERSCHAR_CHARACTER_HASH(c)) : 0;
    for (int w = 0; w < 2; w++)
        if (h == LEADS[w].hash) return w;
    return -1;
}
Ped pedOf(int who) {
    const Entity c = PERSCHAR::VI_GET_PERSISTENT_CHARACTER(LEADS[who].hash);
    if (!c.valid()) return Ped{};
    const Ped p = PERSCHAR::_GET_PERSCHAR_PED_INDEX(c);
    return p.valid() && ENTITY::DOES_ENTITY_EXIST(p) ? p : Ped{};
}
bool isWith(Ped me, Ped other, float* metres = nullptr) {
    if (!other.valid() || other == me || ENTITY::IS_ENTITY_DEAD(other)) return false;
    const Vector3 a = ENTITY::GET_ENTITY_COORDS(me, FALSE), b = ENTITY::GET_ENTITY_COORDS(other, FALSE);
    const float d = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
    if (metres) *metres = d;
    return d <= g_set.distance;
}
bool sceneOrSwitch() {
    return vh::invoke<bool>(0x5729033625EDA6F2ull)  // a cutscene is playing
        || STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS();
}
bool inMission() {
    if (!g_set.pauseInMissions) return false;
    VhFlow f{};
    return getFlowState(&f) && f.running && !f.ticking;  // the game holds the story while a mission runs
}

// ---------- looks ----------
// A look (the game's "outfit collection") is a set of items: the item's id in the low half, its variant in the high one.
using Items = std::vector<uint64_t>;
constexpr uint64_t VISE_LOAD_COLLECTION = 0x564953454F434C31ull, VISE_COLLECTION_ITEM = 0x564953454F434931ull;

Items itemsOf(uint32_t look) {
    Items out;
    if (!isClothes(look)) return out;
    if (nativeExists(VISE_COLLECTION_ITEM)) {
        for (uint32_t i = 0; i < 256; i++) {
            const uint64_t item = vh::invoke<uint64_t>(VISE_COLLECTION_ITEM, look, i);
            if (!item) break;
            out.push_back(item);
        }
        return out;
    }
    // The game's own list: a script array (count at +8, element size at +0x10, elements from +0x28), good until the next
    // WAIT. It writes 24 bytes to its argument. Flag 1: the body too.
    alignas(16) uint64_t got[4] = {};
    if (!vh::invoke<bool>(0x279EBA5C6B88DD2Full, look, reinterpret_cast<uint64_t>(got), 1) || !got[0]) return out;
    const uint8_t* const a = reinterpret_cast<const uint8_t*>(got[0]);
    uint32_t count = 0, size = 0;
    if (!memRead(a + 8, &count, 4) || !memRead(a + 0x10, &size, 4) || !count || count > 256 || size != 8) return out;
    out.resize(count);
    if (!memRead(a + 0x28, out.data(), count * 8)) out.clear();
    return out;
}
bool has(const Items& v, uint64_t item) {  // by id: the same piece can have another variant
    return std::any_of(v.begin(), v.end(), [&](uint64_t i) { return low(i) == low(item); });
}
// What a ped wears that carries one of these tags: the game takes tagged items out of a copy, and the rest is compared.
Items taggedItems(Ped ped, const std::vector<uint32_t>& tags) {
    Items out;
    const uint32_t copy = outfitSave(ped);
    if (!copy) return out;
    const Items all = itemsOf(copy);
    for (uint32_t t : tags)
        for (int n = 0; n < 64 && vh::invoke<bool>(0xE046A2B252AF148Full, copy, t); n++) {}
    const Items left = itemsOf(copy);
    outfitRelease(copy);
    for (uint64_t i : all) if (!has(left, i)) out.push_back(i);
    return out;
}
const std::vector<uint32_t> HEAD_TAGS = {joaat("head"), joaat("heads")};
const std::vector<uint32_t>& bodyTags() {
    static const std::vector<uint32_t> t = [] {
        std::vector<uint32_t> v;
        for (const char* n : {"head", "heads", "hair", "hairstyles", "eyes", "skin", "teeth", "stubble", "beard", "beards", "eyebrows", "eyelashes",
                              "tattoo", "tattoos", "nails", "makeup", "body", "bodies", "hands"}) v.push_back(joaat(n));
        return v;
    }();
    return t;
}
const std::vector<uint32_t>& clothesTags() {
    static const std::vector<uint32_t> t = [] {
        std::vector<uint32_t> v;
        for (const char* n : {"tops", "bikini", "bottoms", "footwear", "accessories", "glasses", "fullbody", "dress", "costume", "swimsuit", "hats",
                              "helmets", "shades", "goggles", "masks", "bandanas", "shirts", "tshirts", "tanktops", "sweatshirts", "hoodies", "basetops",
                              "bras", "jackets", "coats", "vests", "gilets", "pants", "shorts", "skirts", "basebottoms", "boots", "shoes", "socks",
                              "handbags", "backpacks", "dufflebags", "slings", "gloves", "headphones", "armortorso", "armorleg", "armorarm", "necklaces",
                              "neckwear", "watches", "bracelets", "rings", "belts", "holsters"})
            for (const char* p : {"", "alt", "proxy"}) v.push_back(joaat((std::string(p) + n).c_str()));
        return v;
    }();
    return t;
}

struct Body { Items items, head; };
Body g_body[2];       // each lead's body as last seen whole
bool g_listed[2];     // its items are in the log already

// Splits what a lead wears into body and clothes, and remembers the body.
bool learnBody(Ped ped, int who) {
    const uint32_t copy = outfitSave(ped);
    if (!copy) return false;
    const Items worn = itemsOf(copy);
    outfitRelease(copy);
    Body b;
    b.head = taggedItems(ped, HEAD_TAGS);
    if (b.head.empty()) return say("%s has no head to go by (%d items worn)", LEADS[who].name, static_cast<int>(worn.size())), false;
    const Items body = taggedItems(ped, bodyTags()), clothes = taggedItems(ped, clothesTags());
    Items saved;  // everything in this lead's saved outfits is clothes
    for (int s = 1; s <= SLOTS; s++)
        for (uint64_t i : itemsOf(storedClothes(who, SLOT_ID[s]))) saved.push_back(i);
    std::string list;
    for (uint64_t i : worn) {
        const bool isBody = has(body, i), isSaved = has(saved, i), isTagged = has(clothes, i);
        const bool keep = isBody || (!isSaved && !isTagged);
        if (keep) b.items.push_back(i);
        char t[48];
        snprintf(t, sizeof t, " %08X%s%s%s%s", low(i), keep ? "+" : "-", isBody ? "b" : "", isSaved ? "s" : "", isTagged ? "c" : "");
        list += t;
    }
    if (!g_listed[who]) {
        g_listed[who] = true;
        for (size_t at = 0; at < list.size(); at += 600) say("%s's items (+ body, - clothes):%s", LEADS[who].name, list.substr(at, 600).c_str());
    }
    g_body[who] = b;
    return true;
}

// Which saved outfit a lead's clothes are, by the clothes themselves; 0 for none. Of several that fit whole, the largest.
// HINT is the slot the game named for a moment: it may miss a piece or two (a hat taken off, say).
int slotByClothes(Ped ped, int who, int hint) {
    const uint32_t copy = outfitSave(ped);
    if (!copy) return 0;
    const Items worn = itemsOf(copy);
    outfitRelease(copy);
    int best = 0;
    size_t most = 0;
    for (int s = 1; s <= SLOTS; s++) {
        const Items want = itemsOf(storedClothes(who, SLOT_ID[s]));
        if (want.empty()) continue;
        size_t there = 0;
        for (uint64_t i : want) there += has(worn, i);
        if (there == want.size() && (there > most || (there == most && s == hint))) best = s, most = there;
        if (!best && s == hint && there * 3 >= want.size() * 2) best = s;  // MOST stays 0: a whole fit wins
    }
    return best;
}

// Loads a look and waits for it. The request comes back in REQUEST (12 bytes).
bool load(uint32_t look, Entity& request) {
    vh::invoke<bool>(VISE_LOAD_COLLECTION, look);
    request = vh::invoke<Entity>(0xAFA09F8BEEEE7FB7ull, look);
    request.b &= 0xFFFFFFFFull;
    if (!request.valid()) return say("the game gave no request for look %08X", look), false;
    const ULONGLONG until = GetTickCount64() + 5000;
    while (!vh::invoke<bool>(0xFCB8DFE9665755DBull, request)) {
        if (GetTickCount64() > until) return say("look %08X did not load in 5 s", look), false;
        WAIT(0);
    }
    return true;
}
// Puts a whole look on a ped, in place of everything it wears. Waits for the game, so only from scriptMain.
bool dress(Ped ped, uint32_t look) {
    if (!nativeExists(VISE_LOAD_COLLECTION)) return outfitApply(ped, look) != FALSE;  // plain ViceHook does it all
    // VISE's own outfitApply uses a native that doesn't dress peds reliably, so the documented steps are taken here.
    Entity request{};
    if (!load(look, request)) return false;
    if (!ENTITY::DOES_ENTITY_EXIST(ped)) return say("the partner left while the clothes loaded"), false;
    return vh::invoke<bool>(0x33E80177B03DA5B6ull, ped, request, false);
}
uint32_t g_look;  // the look the partner wears now, kept while they do: the game drops pieces of a look let go too early
void hold(uint32_t look) {
    if (g_look && g_look != look) outfitRelease(g_look);
    g_look = look;
}

// Dresses a lead in stored clothes, body and all. False: they are as they were (or as near as could be).
bool dressIn(Ped ped, int who, uint32_t clothes, uint32_t ownLook) {
    const char* name = LEADS[who].name;
    if (clothes != 0 && std::find(g_copy[who], g_copy[who] + SLOTS + 1, clothes) != g_copy[who] + SLOTS + 1) return dress(ped, clothes);  // our copies have a body
    if (!learnBody(ped, who) && g_body[who].items.empty()) return false;
    const Body body = g_body[who];
    Items want = itemsOf(clothes);
    if (want.empty()) return say("%s's clothes %08X can't be read", name, clothes), false;
    const size_t pieces = want.size();
    for (uint64_t i : body.items) if (!has(want, i)) want.push_back(i);

    const bool vise = nativeExists(VISE_LOAD_COLLECTION) != FALSE;
    Entity request{};
    if (vise && !load(clothes, request)) return false;  // a look only takes pieces the game has loaded
    const uint32_t look = low(vh::invoke<uint64_t>(0xF3C87E2F9F2FF6B1ull));
    if (!isClothes(look)) return say("the game gave no new look"), false;
    Items missing = want;
    bool shown = false;  // plain ViceHook can only load clothes by putting them on
    for (int round = 0; round < (vise ? 1 : 2) && !missing.empty(); round++) {
        if (round) shown = true, outfitApply(ped, clothes);
        const ULONGLONG until = GetTickCount64() + (vise || round ? 2000 : 0);
        for (;;) {
            Items left;
            for (uint64_t i : missing) if (!vh::invoke<bool>(0x702229C7017811F7ull, look, i)) left.push_back(i);
            missing = left;
            if (missing.empty() || GetTickCount64() >= until) break;
            WAIT(0);
        }
    }
    bool ok = missing.size() * 4 <= want.size();
    for (uint64_t i : missing) {
        say("the game didn't take item %016llX (%s)", static_cast<unsigned long long>(i), has(body.items, i) ? "body" : "clothes");
        if (has(body.head, i)) ok = false;
    }
    if (ok) ok = dress(ped, look);
    if (ok) hold(look);
    else outfitRelease(look);
    if (ok) {  // look again when the game has finished
        const ULONGLONG until = GetTickCount64() + 1000;
        while (GetTickCount64() < until) WAIT(0);
        if (!ENTITY::DOES_ENTITY_EXIST(ped)) return true;
        const uint32_t now = outfitSave(ped);
        const Items worn = itemsOf(now);
        if (now) outfitRelease(now);
        int lost = 0;
        for (uint64_t i : want) lost += !has(worn, i);
        ok = std::all_of(body.head.begin(), body.head.end(), [&](uint64_t i) { return has(worn, i); });
        say("%s: %d clothes + %d body items put on, %d worn now, %d not there%s", name, static_cast<int>(pieces), static_cast<int>(want.size() - pieces),
            static_cast<int>(worn.size()), lost, ok ? "" : ": THE HEAD IS MISSING");
        shown = !ok;
    }
    if (!ok && shown && ownLook) say("%s's own look given back: %s", name, dress(ped, ownLook) ? "yes" : "NO");
    return ok;
}

// ---------- matching ----------
uint32_t g_before;         // what the partner wore before the first match (our own copy: released by us)
int g_beforeWho = -1;
int g_dressedWho = -1, g_dressedSlot, g_mySlot;  // the match in force, to dress the partner again when remade
Ped g_dressedPed;
int g_waitSlot;            // your slot, when the partner was too far away to match: done when they come near

void forgetMatch() { g_dressedWho = -1, g_dressedSlot = 0, g_mySlot = 0, g_dressedPed = Ped{}, g_waitSlot = 0; }

int findMatch(int who, int slot) {  // the other lead's slot that goes with this one, 0 for none
    for (const Pair& p : g_set.pairs)
        if ((who == 0 ? p.jason : p.lucia) == slot) return who == 0 ? p.lucia : p.jason;
    const std::string mine = nameOf(who, slot);
    for (int s = 1; s <= SLOTS; s++)
        if (same(mine, nameOf(1 - who, s))) return s;
    return 0;
}

void matchPartner(Ped me, int who, int slot, bool asked) {
    const int other = 1 - who;
    const char* o = LEADS[other].name;
    auto tell = [&](const std::string& t) { if (asked || g_notify) toast(t); };
    const int s = findMatch(who, slot);
    Entry e{};
    if (!s && (!readEntry(other, 1, e) || !readEntry(who, 1, e))) {  // that isn't the same as having no such outfit
        say("no match for %s's slot %d: the game's outfit names aren't known now", LEADS[who].name, slot);
        if (asked || g_enabled) tell("The outfit names can't be read right now");
        return;
    }
    if (!s) {
        say("%s has no outfit to go with %s's slot %d %s", o, LEADS[who].name, slot, label(who, slot).c_str());
        if (asked || g_enabled) tell(std::string(o) + " has no " + label(who, slot));
        return;
    }
    const Ped ped = pedOf(other);
    float metres = -1;
    if (!isWith(me, ped, &metres)) {
        say("match: %s slot %d %s, but not with you (%.0f m)", o, s, label(other, s).c_str(), metres);
        if (asked) tell(std::string(o) + " is not with you");
        else g_waitSlot = slot;
        return;
    }
    const uint32_t clothes = clothesOfSlot(other, s);
    if (!isClothes(clothes)) {
        say("match: %s slot %d %s, but the game gives no clothes for it and it hasn't been worn since the game started", o, s, label(other, s).c_str());
        if (asked || g_enabled) tell(std::string("Put ") + label(other, s) + " on as " + o + " once, so the mod can learn it");
        return;
    }
    if (!g_enabled && !asked) return say("match: %s slot %d %s, clothes %08X, %.0f m away. Not changed: the switch is off", o, s, label(other, s).c_str(), clothes, metres);
    if (inMission()) {
        say("match found, but a mission is running");
        if (asked) tell("Not during a mission");
        return;
    }
    if (g_beforeWho != other && !taggedItems(ped, HEAD_TAGS).empty()) {  // keep their own look, once
        if (g_before) outfitRelease(g_before);
        g_before = outfitSave(ped), g_beforeWho = g_before ? other : -1;
    }
    const bool on = dressIn(ped, other, clothes, g_beforeWho == other ? g_before : 0);
    say("%s: %s slot %d %s, clothes %08X", on ? "dressed" : "NOT dressed", o, s, label(other, s).c_str(), clothes);
    if (on) g_dressedWho = other, g_dressedSlot = s, g_mySlot = slot, g_dressedPed = ped;
    if (!on) tell(std::string(o) + " could not change clothes (see MatchingOutfits.log)");
    else if (g_notify) toast(std::string(o) + " changed into " + label(other, s));
}

void undo(bool asked) {
    forgetMatch();
    if (g_beforeWho < 0) {
        if (asked) toast("Nothing to give back");
        return;
    }
    const Ped ped = pedOf(g_beforeWho);
    if (!ped.valid() || ped == PLAYER::PLAYER_PED_ID()) {
        if (asked) toast(std::string(LEADS[g_beforeWho].name) + " is not here as your partner");
        return;
    }
    const bool on = dress(ped, g_before);
    say("%s's own look given back: %s", LEADS[g_beforeWho].name, on ? "yes" : "NO");
    if (asked) toast(on ? std::string(LEADS[g_beforeWho].name) + " has their own clothes back" : "That didn't work (see MatchingOutfits.log)");
    if (on) hold(g_before), g_before = 0, g_beforeWho = -1;
}

// ---------- menus ----------
void setEnabled(bool on) { g_enabled = on; if (!on) g_wantUndo = true; }
struct Row { const char* label; const char* help; volatile bool* flag; };
const Row ROWS[] = {
    {"Match Now", "Dresses your partner to match what you have on, once.", &g_wantMatch},
    {"Give Back Their Clothes", "Puts your partner back in what they wore before the first match.", &g_undoPressed},
    {"Reload Settings", "Reads MatchingOutfits.ini again.", &g_wantReload},
};
const char* const SWITCH = "Match My Partner's Outfit";
const char* const SWITCH_HELP = "When you change into a saved outfit, your partner changes into theirs of the same name.";
const char* const NOTIFY = "Show Messages";
const char* const NOTIFY_HELP = "Shows a message when your partner changes, or has no outfit of that name.";

void KEROSENE_CALL onKeroRow(void* row) { *static_cast<const Row*>(row)->flag = true; }
void KEROSENE_CALL onKeroSwitch(void*, int32_t v) { setEnabled(v != 0); }
void KEROSENE_CALL onKeroNotify(void*, int32_t v) { g_notify = v != 0; }
void KEROSENE_CALL onKeroOff(void*, const KeroEventV1*) { g_wantUndo = true; }
void KEROSENE_CALL onKeroStatus(void*, char* out, uint32_t cap) {
    snprintf(out, cap, "Jason %d, Lucia %d%s", g_showSlot[0], g_showSlot[1], g_showWith ? ", together" : "");
}
void onHookRow(int, int, int, void* row) { *static_cast<const Row*>(row)->flag = true; }
void onHookSwitch(int, int, int v, void*) { setEnabled(v != 0); }
void onHookNotify(int, int, int v, void*) { g_notify = v != 0; }

// ---------- the script ----------
void scriptMain() {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(g_module, path, sizeof path);
    g_dir = path;
    g_dir.erase(g_dir.find_last_of("\\/") + 1);
    DeleteFileA((g_dir + "MatchingOutfits.log").c_str());
    say(MOD_NAME " " MOD_VERSION " loaded, ViceHook %08X, dresses through %s", getHookVersion(), nativeExists(VISE_LOAD_COLLECTION) ? "VISE" : "ViceHook");
    loadIni(true);

    const int page = menuPageAdd(g_module, MOD_NAME);
    VhMenuItem sw{};
    sw.size = sizeof sw, sw.kind = VH_ITEM_TOGGLE, sw.label = SWITCH, sw.value = g_enabled, sw.callback = onHookSwitch;
    menuItemAdd(page, &sw);
    sw.label = NOTIFY, sw.value = g_notify, sw.callback = onHookNotify;
    menuItemAdd(page, &sw);
    for (const Row& r : ROWS) {
        VhMenuItem i{};
        i.size = sizeof i, i.kind = VH_ITEM_ACTION, i.label = r.label, i.callback = onHookRow, i.ctx = const_cast<Row*>(&r);
        menuItemAdd(page, &i);
    }

    int who = -1;                 // who is being played
    uint32_t last[2] = {};        // their outfit, as both flags told it
    int pending = 0;              // slot just put on, waiting to settle
    ULONGLONG pendingAt = 0, nextLook = 0, nextIni = 0;
    bool listed = false, copied = true;
    int tries = 0;                // looks for the names, since the save was loaded
    ULONGLONG playedAt = 0, lookAgain = 0;
    ULONGLONG redressAt = 0;      // not again before this
    int wornSlot = -1;            // the saved outfit you have on, -1 while not known
    int seen = -1, seenTimes = 0; // what the clothes said last, and how often in a row
    int hint = 0;                 // the slot the game named last, for a moment or for good
    ULONGLONG clothesAt = 0, nearAt = 0;

    for (;; WAIT(0)) {
        const ULONGLONG now = GetTickCount64();
        g_finder.step();
        if (now >= nextIni) {
            nextIni = now + 2000;
            FILETIME t{};
            if (iniTime(t) && CompareFileTime(&t, &g_iniTime) != 0) g_wantReload = true;
        }
        if (g_wantReload) g_wantReload = false, loadIni(false);
        const bool asked = g_wantMatch || g_wantUndo || g_undoPressed;
        if (now < nextLook && !asked) continue;
        nextLook = now + 250;

        const Ped me = PLAYER::PLAYER_PED_ID();
        const int w = whoIs(me);
        if (w < 0 || sceneOrSwitch()) {
            pending = 0;
            if (w < 0) who = -1;
            if (now - playedAt > 5000) tries = 0, lookAgain = 0;  // a save is loading: the names will be elsewhere
            if (g_wantMatch) g_wantMatch = false, toast("Not right now");
            continue;  // undo and the report wait for a better moment
        }
        if (!playedAt) playedAt = now;
        if (!tries && !lookAgain) lookAgain = now + 2000;
        playedAt = now;
        Entry probe{};
        if (!g_finder.busy() && tries < 4 && lookAgain && now >= lookAgain && (!tries || !readEntry(0, 1, probe) || !readEntry(1, 1, probe)))
            g_finder.start(!tries), tries++, lookAgain = now + 60000, listed = false;
        const uint32_t act[2] = {activeOutfit(w, false), activeOutfit(w, true)};
        if (w != who) {  // the game started, or you switched: what you have on now is not a swap
            who = w, last[0] = act[0], last[1] = act[1], pending = 0, copied = false;
            wornSlot = slotOf(act[0]) ? slotOf(act[0]) : -1, seen = -1, hint = 0, clothesAt = now + 1000;
            forgetMatch();
            say("playing as %s, outfit %08X / %08X (slot %d / %d)", LEADS[w].name, act[0], act[1], slotOf(act[0]), slotOf(act[1]));
        }
        if (!listed && tries && !g_finder.busy()) {
            listed = true;
            if (g_table[0] && g_table[1]) tries = 1;  // all well: the tries are for searches that fail
            for (int l = 0; l < 2; l++) {
                std::string t;
                for (int s = 1; s <= SLOTS; s++) {
                    const std::string n = nameOf(l, s);
                    if (n.empty()) continue;
                    char c[24];
                    snprintf(c, sizeof c, " (%08X)", storedClothes(l, SLOT_ID[s]));
                    t += " " + std::to_string(s) + "=" + n + c;
                }
                say("%s's saved outfits:%s", LEADS[l].name, t.empty() ? " none known" : t.c_str());
            }
        }
        for (int i = 0; i < 2; i++) {
            if (act[i] == last[i]) continue;
            say("%s's outfit (%d) changed: %08X -> %08X (slot %d)", LEADS[w].name, i, last[i], act[i], slotOf(act[i]));
            last[i] = act[i];
            copied = false;
            if (const int s = slotOf(act[i])) {
                forgetMatch();
                pending = hint = s, pendingAt = now;
                if (wornSlot == s) wornSlot = 0;  // put on again: that counts
            } else {
                pending = 0;  // the clothes will tell
            }
            seen = -1, clothesAt = now + 750;
        }
        // Not marked with a saved slot: look at the clothes, now and then. When they changed, look at every turn
        // until five answers in a row agree (over a second), so passing over outfits in the wardrobe's list doesn't count.
        const bool marked = slotOf(act[0]) && slotOf(act[1]);
        if (!marked && !pending && now >= clothesAt) {
            const int s = slotByClothes(me, w, hint);
            seenTimes = s == seen ? seenTimes + 1 : 1, seen = s;
            clothesAt = seenTimes >= 5 ? now + 1000 : now;
            if (seenTimes == 5 && s != wornSlot) {
                say("%s's clothes are %s", LEADS[w].name, s ? ("slot " + std::to_string(s) + " " + label(w, s)).c_str() : "not a saved outfit");
                forgetMatch();
                if (s && wornSlot >= 0) pending = s, pendingAt = now - 750;  // the first look after a start or switch isn't a swap
                wornSlot = s;
            }
        }
        const int mySlot = marked ? slotOf(act[0]) : pending ? pending : wornSlot > 0 ? wornSlot : 0;
        const Ped partner = pedOf(1 - w);
        const bool with = isWith(me, partner);
        if (!with) nearAt = 0;
        g_showSlot[w] = mySlot, g_showWith = with;
        g_showSlot[1 - w] = g_dressedWho == 1 - w ? g_dressedSlot : slotOf(activeOutfit(1 - w, false));

        if (g_wantUndo || g_undoPressed) {
            const bool pressed = g_undoPressed;
            g_wantUndo = g_undoPressed = false;
            undo(pressed);
        }
        if (!copied && marked && !pending) copied = true, keepCopy(me, w, mySlot);
        const bool namesSoon = g_finder.busy() && (!g_table[1 - w] || nameOf(w, mySlot ? mySlot : 1).empty()) && now - pendingAt < 60000;
        if (g_wantMatch) {
            g_wantMatch = false, pending = 0;
            const int s = marked ? mySlot : slotByClothes(me, w, hint);
            if (s) matchPartner(me, w, s, true);
            else toast("You're not wearing a saved outfit");
        } else if (pending && now - pendingAt >= 750 && !namesSoon) {  // let your own change finish first
            const int s = pending;
            pending = 0, wornSlot = s;
            matchPartner(me, w, s, false);
        } else if (g_waitSlot && g_enabled && with) {  // too far away then, here now
            if (!nearAt) nearAt = now;
            else if (now - nearAt >= 2000) {
                const int s = g_waitSlot;
                g_waitSlot = 0;
                matchPartner(me, w, s, false);
            }
        } else if (g_enabled && g_dressedWho == 1 - w && with && partner != g_dressedPed && now >= redressAt && !inMission()) {
            // the game made the partner again (they left and came back), in their old clothes
            g_dressedPed = partner, redressAt = now + 15000;
            const bool on = dressIn(partner, 1 - w, clothesOfSlot(1 - w, g_dressedSlot), g_beforeWho == 1 - w ? g_before : 0);
            say("%s came back: matched again: %s", LEADS[1 - w].name, on ? "yes" : "NO");
        }
    }
}

}  // namespace

// ---------- Kerosene ----------
KEROSENE_ADDON_MANIFEST(MOD_ID, MOD_NAME, MOD_VERSION, 1);
extern "C" {
KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* out) {
    out->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    out->abi_minor = 1;
    snprintf(out->id, sizeof out->id, "%s", MOD_ID);
    snprintf(out->name, sizeof out->name, "%s", MOD_NAME);
    snprintf(out->version, sizeof out->version, "%s", MOD_VERSION);
    return KEROSENE_OK;
}
KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* api) {
    if (api->abi_major != KEROSENE_ADDON_ABI_MAJOR || !KEROSENE_API_HAS(api, subscribe)) return KEROSENE_UNSUPPORTED_ABI;
    void* c = api->context;
    g_kero = api;
    g_enabled = false;  // the saved switch below says
    const KeroMenu page = api->menu_create(c, MOD_NAME);
    const KeroItem sw = api->add_toggle(c, page, SWITCH, SWITCH_HELP, 0, onKeroSwitch, nullptr);
    api->item_set_saved(c, sw, 1);
    g_notify = true;
    api->item_set_saved(c, api->add_toggle(c, page, NOTIFY, NOTIFY_HELP, 1, onKeroNotify, nullptr), 1);
    api->add_info(c, page, "Saved Outfit Worn", "The wardrobe slot each lead has on (0: not a saved outfit).", onKeroStatus, nullptr);
    for (const Row& r : ROWS) api->add_action(c, page, r.label, r.help, onKeroRow, const_cast<Row*>(&r));
    api->subscribe(c, KEROSENE_EVENT_EFFECTS_OFF, onKeroOff, nullptr);
    return KEROSENE_OK;
}
KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown(void) { g_kero = nullptr; }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        scriptRegister(module, scriptMain);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
    }
    return TRUE;
}
