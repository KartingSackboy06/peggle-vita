// peggle_native.cpp - the native half of NativeHost (shims_cs/Sexy/VitaHost.cs): image decoding and the music player.
// The C# bodies are replaced by calls to these functions (BodyOverrides "NativeHost.*" in Cs2Cpp/Program.cs).
//
//  * peggle_decode_image: PNG / JPG / GIF -> uint[] of RGBA bytes (R in the lowest byte, straight alpha, like Android's BitmapFactory with
//    InPremultiplied=false: ImageFileLoader premultiplies itself). Uses stb_image (vita/third_party/stb_image.h, fetched by vita/build.sh).
//  * peggle_music_*: see peggle_music.cpp.
#include "xna_shim.h"
#include "zuma_log.h"
#include "zuma_memtrack.h"
#include "peggle_prof.h"
#include <cstdio>
#ifdef __vita__
#include <malloc.h>
#endif
#include <cstring>
#include <cstdlib>
#include <string>
#include <chrono>
#include <mutex>
#include <atomic>

size_t peggle_image_cache_release();

#if __has_include("stb_image.h")
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"
#define PEGGLE_HAVE_STB_IMAGE 1
#endif

static std::string g_lastLoad;
// loader.cfg hover_volume: the main menu's hover sound in percent of how the file plays at the game's current effects volume (250 = 2.5 times)
int g_hover_volume = 350;
float peggle_hover_volume() { return (float)g_hover_volume / 100.0f; }

// r66 profiler: the loader calls NoteLoad, then reads the file, then decodes. Per thread: when NoteLoad ran, and when the previous decode ended.
static thread_local unsigned long long t_noteUs = 0, t_prevEndUs = 0;
void peggle_note_load(const cs::String& path) { g_lastLoad = path.IsNull() ? std::string() : path.str(); t_noteUs = peggle_prof_us(); }
const char* peggle_last_load() { return g_lastLoad.c_str(); }

// Diagnostic: decoded pixel buffers that have not been freed yet, by source path (leak hunting; the game has no GC).
#include <mutex>
#include <unordered_map>
#include <map>
static std::mutex g_pixMx;
static std::unordered_map<const void*, std::pair<std::string, int>> g_livePix;
void peggle_untrack_pixels(const void* p) { std::lock_guard<std::mutex> l(g_pixMx); g_livePix.erase(p); }
void peggle_dump_live_pixels()
{
    std::lock_guard<std::mutex> l(g_pixMx);
    long long tot = 0; for (auto& kv : g_livePix) tot += kv.second.second;
    ZLOG("[pix-live] %d decoded buffers not freed, %d MB\n", (int)g_livePix.size(), (int)(tot / 1048576));
    std::multimap<int, std::string> top;
    for (auto& kv : g_livePix) top.insert({kv.second.second, kv.second.first});
    int k = 0;
    for (auto it = top.rbegin(); it != top.rend() && k < 25; ++it, ++k) ZLOG("[pix-live]   %d KB  %s\n", it->first / 1024, it->second.c_str());
    std::fflush(stderr);
}
// ---- decoded-image cache. The menus unload their art when you leave them and load it again when you come back; for the big sheets the PNG decode
// is part of that wait, so the decoder's output is kept (least recently used goes first). Only the decode is saved: the file is still read, and the
// pixel processing and GPU upload still run. loader.cfg image_cache_mb sets the size (0 = off).
// Off by default since r42: in the r40 log the levelthumbs_bonus sheet failed to upload (GL error 0x501) with a 64 MB cache, and the
// add-on level pages drew wrong from then on. Graphics memory is nearly full on that screen, so the cache's RAM is the likely cause.
int g_image_cache_mb = 0;
namespace {
const long long kCacheMinPixels = 1000000;                 // smaller images decode quickly
const int kCacheSlots = 24;
const int kCacheHeapLimit = 128 * 1024 * 1024;             // of the 176 MB heap: never cache past this
struct CacheEntry { uint64_t key; int len, w, h; unsigned char* px; unsigned long used; };
CacheEntry g_cache[kCacheSlots];                           // fixed array: nothing is allocated while the lock is held
size_t g_cacheBytes = 0;
unsigned long g_cacheClock = 0;
std::mutex g_cacheMx;

uint64_t cache_key(const unsigned char* p, int n)           // FNV-1a over the whole file, 4 bytes at a time
{
    uint64_t k = 1469598103934665603ull;
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t v; std::memcpy(&v, p + i, 4); k = (k ^ v) * 1099511628211ull; }
    for (; i < n; i++) k = (k ^ p[i]) * 1099511628211ull;
    return k;
}
size_t cache_free_slot(int i)                              // lock held
{
    size_t b = (size_t)g_cache[i].w * g_cache[i].h * 4;
    std::free(g_cache[i].px);
    g_cache[i] = CacheEntry{};
    g_cacheBytes -= b;
    return b;
}
size_t cache_drop_oldest()                                 // lock held
{
    int best = -1;
    for (int i = 0; i < kCacheSlots; i++) if (g_cache[i].px && (best < 0 || g_cache[i].used < g_cache[best].used)) best = i;
    return best < 0 ? 0 : cache_free_slot(best);
}
int heap_in_use()
{
#ifdef __vita__
    return (int)mallinfo().uordblks;
#else
    return 0;
#endif
}
bool cache_size_of(uint64_t key, int len, int& w, int& h)
{
    std::lock_guard<std::mutex> l(g_cacheMx);
    for (auto& e : g_cache) if (e.px && e.key == key && e.len == len) { w = e.w; h = e.h; return true; }
    return false;
}
bool cache_copy(uint64_t key, int len, int w, int h, void* dst)
{
    std::lock_guard<std::mutex> l(g_cacheMx);
    for (auto& e : g_cache) if (e.px && e.key == key && e.len == len && e.w == w && e.h == h) {
        std::memcpy(dst, e.px, (size_t)w * h * 4);
        e.used = ++g_cacheClock;
        return true;
    }
    return false;
}
void cache_keep(uint64_t key, int len, int w, int h, unsigned char* px)   // takes ownership of px (a malloc block)
{
    size_t bytes = (size_t)w * h * 4, cap = (size_t)(g_image_cache_mb > 0 ? g_image_cache_mb : 0) * 1024 * 1024;
    std::lock_guard<std::mutex> l(g_cacheMx);
    for (auto& e : g_cache) if (e.px && e.key == key && e.len == len) { std::free(px); return; }
    if (bytes > cap) { std::free(px); return; }
    while (g_cacheBytes + bytes > cap && cache_drop_oldest()) {}
    while (heap_in_use() > kCacheHeapLimit && cache_drop_oldest()) {}
    if (heap_in_use() > kCacheHeapLimit) { std::free(px); return; }
    int slot = -1;
    for (int i = 0; i < kCacheSlots; i++) if (!g_cache[i].px) { slot = i; break; }
    if (slot < 0) { cache_drop_oldest(); for (int i = 0; i < kCacheSlots; i++) if (!g_cache[i].px) { slot = i; break; } }
    if (slot < 0) { std::free(px); return; }
    g_cache[slot] = CacheEntry{ key, len, w, h, px, ++g_cacheClock };
    g_cacheBytes += bytes;
}
unsigned long long now_us()
{
    return (unsigned long long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
unsigned ms_since(unsigned long long t0) { return (unsigned)((now_us() - t0) / 1000); }
}  // namespace

// ---- r66 font cache: a small cache just for the Overload24 font sheets. The game loads the same three files (Overload24_.gif,
// Overload24-Outline_.gif, Overload24-Gradient.png) about 120 times per boot (once per font variant), and each load decoded them again (5.6 s in
// the r66 timing logs). Only these names are kept (the general cache above stays off), 3 MB at most, and it is given back when memory runs short.
// The first hit of each entry is checked against a fresh decode (logged as [fontcache]); a mismatch drops the entry and uses the fresh decode.
namespace {
const int kFontSlots = 6;
const size_t kFontCapBytes = 3u * 1024u * 1024u;
struct FontEntry { uint64_t key; int len, w, h; unsigned char* px; bool verified; };
FontEntry g_font[kFontSlots];
size_t g_fontBytes = 0;
std::mutex g_fontMx;
std::atomic<unsigned long long> g_fontHits(0);

bool is_font_sheet(const std::string& path)
{
    size_t s = path.find_last_of('/');
    const char* n = path.c_str() + (s == std::string::npos ? 0 : s + 1);
    return std::strncmp(n, "Overload24", 10) == 0;
}
bool font_size_of(uint64_t key, int len, int& w, int& h)
{
    std::lock_guard<std::mutex> l(g_fontMx);
    for (auto& e : g_font) if (e.px && e.key == key && e.len == len) { w = e.w; h = e.h; return true; }
    return false;
}
bool font_copy(uint64_t key, int len, int w, int h, void* dst, bool& wasVerified)
{
    std::lock_guard<std::mutex> l(g_fontMx);
    for (auto& e : g_font) if (e.px && e.key == key && e.len == len && e.w == w && e.h == h) {
        std::memcpy(dst, e.px, (size_t)w * h * 4);
        wasVerified = e.verified;
        return true;
    }
    return false;
}
void font_set_verified(uint64_t key, int len, bool ok)      // ok: keep it and mark it checked; !ok: drop it
{
    std::lock_guard<std::mutex> l(g_fontMx);
    for (auto& e : g_font) if (e.px && e.key == key && e.len == len) {
        if (ok) e.verified = true;
        else { g_fontBytes -= (size_t)e.w * e.h * 4; std::free(e.px); e = FontEntry{}; }
        return;
    }
}
bool font_keep(uint64_t key, int len, int w, int h, unsigned char* px)   // true: the cache took ownership of px (a malloc block)
{
    size_t bytes = (size_t)w * h * 4;
    std::lock_guard<std::mutex> l(g_fontMx);
    for (auto& e : g_font) if (e.px && e.key == key && e.len == len) return false;
    if (g_fontBytes + bytes > kFontCapBytes) return false;
    for (auto& e : g_font) if (!e.px) {
        e = FontEntry{ key, len, w, h, px, false };
        g_fontBytes += bytes;
        ZLOG("[fontcache] stored %dx%d (%d KB), cache now %d KB\n", w, h, (int)(bytes / 1024), (int)(g_fontBytes / 1024));
        std::fflush(stderr);
        return true;
    }
    return false;
}
size_t font_release()
{
    std::lock_guard<std::mutex> l(g_fontMx);
    size_t total = g_fontBytes;
    for (auto& e : g_font) if (e.px) { std::free(e.px); e = FontEntry{}; }
    g_fontBytes = 0;
    return total;
}
}  // namespace

// memory ran short somewhere: give the whole cache back. Returns the bytes released (0 if it was empty or is in use right now).
size_t peggle_image_cache_release()
{
    const size_t fontBytes = font_release();   // r66: the font cache goes first (it re-fills on the next load)
    if (!g_cacheMx.try_lock()) return fontBytes;
    size_t total = fontBytes, b;
    while ((b = cache_drop_oldest()) != 0) total += b;
    g_cacheMx.unlock();
    if (total) { std::fprintf(stderr, "[cache] released %d MB (memory was short)\n", (int)(total / 1048576)); std::fflush(stderr); }
    return total;
}

cs::Array<uint32_t>* peggle_decode_image(cs::Array<uint8_t>* data, int& w, int& h)
{
    w = 0; h = 0;
    const unsigned long long profEntryUs = peggle_prof_us();
#ifdef PEGGLE_HAVE_STB_IMAGE
    if (!data || data->Length() <= 0) return nullptr;
    int comp = 0;
    const unsigned char* file = (const unsigned char*)data->begin();
    const int fileLen = data->Length();
    uint64_t key = 0;
    cs::Array<uint32_t>* out = nullptr;
    unsigned char* px = nullptr;
    unsigned long long t0 = now_us();
    int iw = 0, ih = 0;
    // r66 font cache (only the Overload24 sheets)
    const bool fontCand = is_font_sheet(g_lastLoad);
    uint64_t fkey = 0;
    bool fontHit = false;
    unsigned char* freshPx = nullptr;   // set when a font-cache check found a mismatch and this fresh decode is used instead
    if (fontCand) {
        fkey = cache_key(file, fileLen);
        int cw = 0, ch = 0;
        if (font_size_of(fkey, fileLen, cw, ch)) {
            out = new cs::Array<uint32_t>(cw * ch);
            bool wasVerified = false;
            if (font_copy(fkey, fileLen, cw, ch, out->begin(), wasVerified)) {
                w = cw; h = ch; fontHit = true; ++g_fontHits;
                if (!wasVerified) {
                    int vw = 0, vh = 0, vc = 0;
                    unsigned char* fresh = stbi_load_from_memory(file, fileLen, &vw, &vh, &vc, 4);
                    const bool same = fresh && vw == w && vh == h && std::memcmp(fresh, out->begin(), (size_t)w * h * 4) == 0;
                    if (same) { ZLOG("[fontcache] first reuse of %s (%dx%d): cached pixels are identical to a fresh decode\n", g_lastLoad.c_str(), w, h); }
                    else { std::fprintf(stderr, "[fontcache] first reuse of %s (%dx%d): MISMATCH, entry dropped, using the fresh decode\n", g_lastLoad.c_str(), w, h); std::fflush(stderr); }   // always logged
                    font_set_verified(fkey, fileLen, same);
                    if (same) { stbi_image_free(fresh); }
                    else { delete out; out = nullptr; fontHit = false; freshPx = fresh; if (fresh) { w = vw; h = vh; } }
                }
            } else { delete out; out = nullptr; }
        }
    }
    if (!out && g_image_cache_mb > 0 && stbi_info_from_memory(file, fileLen, &iw, &ih, &comp) && (long long)iw * ih >= kCacheMinPixels) {
        key = cache_key(file, fileLen);
        int cw = 0, ch = 0;
        if (cache_size_of(key, fileLen, cw, ch)) {
            out = new cs::Array<uint32_t>(cw * ch);
            if (cache_copy(key, fileLen, cw, ch, out->begin())) { w = cw; h = ch; }
            else { delete out; out = nullptr; }   // dropped in between: decode after all
        }
    }
    const bool hit = out != nullptr;
    if (!hit && freshPx) px = freshPx;
    else if (!hit) {
        px = stbi_load_from_memory(file, fileLen, &w, &h, &comp, 4);
        if (!px && peggle_image_cache_release()) px = stbi_load_from_memory(file, fileLen, &w, &h, &comp, 4);
    }
    const unsigned decodeMs = ms_since(t0);
    {   // r66 profiler: one line per image. read = NoteLoad -> decode starts (resolve + file read); decode = PNG decode (or cache copy);
        // gap = previous image's decode end -> this NoteLoad (premultiply, texture upload hand-off, waiting for the GL thread, resource bookkeeping)
        const unsigned long long endUs = peggle_prof_us();
        const unsigned long long readUs = t_noteUs && profEntryUs >= t_noteUs ? profEntryUs - t_noteUs : 0;
        const unsigned long long gapUs = t_prevEndUs && t_noteUs > t_prevEndUs ? t_noteUs - t_prevEndUs : 0;
        const unsigned long long decUs = endUs - profEntryUs;
        t_prevEndUs = endUs;
        const unsigned long long nImg = ++g_prof_images;
        g_prof_read_us += readUs; g_prof_decode_us += decUs; g_prof_gap_us += gapUs;
        const char* nm = g_lastLoad.c_str();
        const char* sl = std::strrchr(nm, '/'); if (sl) nm = sl + 1;
        PPROF("img %llu t=%u read=%llu decode=%llu gap_before=%llu ms %dx%d %d KB%s %s\n", nImg, (unsigned)(endUs / 1000), readUs / 1000, decUs / 1000, gapUs / 1000, w, h, fileLen / 1024, hit ? (fontHit ? " (font cache hit)" : " (cache hit)") : "", nm);
        if ((nImg % 50) == 0)
            PPROF("TOTALS after %llu images: read %llu ms, decode %llu ms, gap %llu ms | gl-thread pumps %llu (%llu jobs, %llu ms, max backlog %llu) | loader waited %llu ms in %llu waits | font cache hits %llu\n", nImg,
                  (unsigned long long)g_prof_read_us / 1000, (unsigned long long)g_prof_decode_us / 1000, (unsigned long long)g_prof_gap_us / 1000,
                  (unsigned long long)g_prof_pumps, (unsigned long long)g_prof_pump_jobs, (unsigned long long)g_prof_pump_us / 1000, (unsigned long long)g_prof_backlog_max,
                  (unsigned long long)g_prof_wait_us / 1000, (unsigned long long)g_prof_waits, (unsigned long long)g_fontHits.load());
    }
#ifndef PEGGLE_RELEASE
    {   // debug build: progress line every 25 images (count, size, heap in use, GPU texture bytes). Not compiled in release: mallinfo() walks the whole heap.
        static int n = 0;
        if ((++n % 25) == 0 || n <= 3) {
#ifdef __vita__
            int heapKB = mallinfo().uordblks / 1024;
#else
            int heapKB = 0;
#endif
            ZLOG("[load] image #%d %dx%d, heap in use %d KB, GPU textures %d MB, file %d KB\n", n, w, h, heapKB, (int)(gfx_tex_bytes() / 1048576ull), (int)(data->Length() / 1024));
            if ((n % 100) == 0) { zuma_mem_report("load"); peggle_dump_live_pixels(); }   // top allocation sites + still-live (leaking) sites
        }
    }
    if ((long long)w * h >= 1000000) { ZLOG("[load] big image %dx%d (%d MB as RGBA): %s\n", w, h, (int)((long long)w * h * 4 / 1048576), g_lastLoad.c_str()); }
    if ((long long)w * h >= kCacheMinPixels) { ZLOG("[time] %s %u ms\n", hit ? "decode skipped, cached copy" : "decode", decodeMs); }
#endif
    delete data;   // the file bytes are a fresh array per call and there is no GC: free them now
    if (hit) {
        std::lock_guard<std::mutex> l(g_pixMx); g_livePix[out] = { g_lastLoad, w * h * 4 };
        return out;
    }
    if (!px) {
        static int logged = 0;
        if (logged++ < 20) { fprintf(stderr, "[image] decode failed: %s\n", stbi_failure_reason()); fflush(stderr); }
        w = h = 0;
        return nullptr;   // ImageFileLoader falls back to Texture2D.FromStream (which throws there)
    }
    out = new cs::Array<uint32_t>(w * h);
    { std::lock_guard<std::mutex> l(g_pixMx); g_livePix[out] = { g_lastLoad, w * h * 4 }; }
    std::memcpy(out->begin(), px, (size_t)w * (size_t)h * 4);
    if (key && (long long)w * h >= kCacheMinPixels) cache_keep(key, fileLen, w, h, px);   // stbi allocates with malloc
    else if (fontCand && fkey && !freshPx && font_keep(fkey, fileLen, w, h, px)) {}        // r66: the font cache owns px now
    else stbi_image_free(px);
    return out;
#else
    static bool warned = false;
    if (!warned) { warned = true; ZLOG("[image] no stb_image.h (vita/third_party): no images will load\n"); fflush(stderr); }
    return nullptr;
#endif
}

// music lives in peggle_music.cpp (stb_vorbis)

// ---- on-screen keyboard (Vita IME dialog) for EditManager.TextPromptHandler ----
//  peggle_prompt_start(text) opens the dialog; peggle_prompt_poll() -> 0 still open, 1 OK (peggle_prompt_text() has the text), 2 cancelled.
//  While it is open the renderer calls vglSwapBuffers(GL_TRUE) (sceCommonDialogUpdate) and vita_input.cpp mutes touch + buttons.
#ifdef __vita__
#include <psp2/ime_dialog.h>
#include <psp2/common_dialog.h>
#include <string>
namespace {
const int kImeMax = 40;
bool g_imeRunning = false;
int g_imeResult = 0;
std::string g_imeText;
SceWChar16 g_imeTitle[16], g_imeInit[SCE_IME_DIALOG_MAX_TEXT_LENGTH + 1], g_imeBuf[SCE_IME_DIALOG_MAX_TEXT_LENGTH + 1];

void ToU16(const std::string& in, SceWChar16* out, int maxChars)
{
    int n = 0;
    for (size_t i = 0; i < in.size() && n < maxChars; ) {
        unsigned char c = (unsigned char)in[i];
        unsigned cp = c; int len = 1;
        if (c >= 0xF0) { cp = c & 7; len = 4; } else if (c >= 0xE0) { cp = c & 15; len = 3; } else if (c >= 0xC0) { cp = c & 31; len = 2; }
        for (int k = 1; k < len && i + k < in.size(); k++) cp = (cp << 6) | ((unsigned char)in[i + k] & 63);
        i += (size_t)len;
        if (cp < 0x10000) out[n++] = (SceWChar16)cp;       // characters beyond the BMP are dropped
    }
    out[n] = 0;
}

std::string FromU16(const SceWChar16* in)
{
    std::string r;
    for (int i = 0; in[i] && i < SCE_IME_DIALOG_MAX_TEXT_LENGTH; i++) {
        unsigned cp = in[i];
        if (cp < 0x80) r += (char)cp;
        else if (cp < 0x800) { r += (char)(0xC0 | (cp >> 6)); r += (char)(0x80 | (cp & 63)); }
        else { r += (char)(0xE0 | (cp >> 12)); r += (char)(0x80 | ((cp >> 6) & 63)); r += (char)(0x80 | (cp & 63)); }
    }
    return r;
}
}  // namespace

bool peggle_ime_active() { return g_imeRunning; }

bool peggle_prompt_start(const cs::String& initial)
{
    if (g_imeRunning) return false;
    ToU16("Peggle", g_imeTitle, 15);
    ToU16(initial.IsNull() ? std::string() : initial.str(), g_imeInit, kImeMax);
    std::memset(g_imeBuf, 0, sizeof g_imeBuf);
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    p.supportedLanguages = 0x0001FFFF;
    p.languagesForced = SCE_FALSE;
    p.type = SCE_IME_TYPE_DEFAULT;
    p.option = 0;
    p.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_DEFAULT;
    p.maxTextLength = kImeMax;
    p.title = g_imeTitle;
    p.initialText = g_imeInit;
    p.inputTextBuffer = g_imeBuf;
    int r = sceImeDialogInit(&p);
    if (r < 0) { std::fprintf(stderr, "[ime] sceImeDialogInit failed 0x%08x\n", (unsigned)r); std::fflush(stderr); return false; }
    g_imeRunning = true; g_imeResult = 0;
    return true;
}

int peggle_prompt_poll()
{
    if (!g_imeRunning) return g_imeResult;
    if (sceImeDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_FINISHED) {
        SceImeDialogResult res;
        std::memset(&res, 0, sizeof res);
        sceImeDialogGetResult(&res);
        if (res.button == SCE_IME_DIALOG_BUTTON_ENTER) { g_imeText = FromU16(g_imeBuf); g_imeResult = 1; }
        else g_imeResult = 2;
        sceImeDialogTerm();
        g_imeRunning = false;
    }
    return g_imeRunning ? 0 : g_imeResult;
}

cs::String peggle_prompt_text() { return cs::String(g_imeText); }
#else
bool peggle_ime_active() { return false; }
bool peggle_prompt_start(const cs::String&) { return false; }
int peggle_prompt_poll() { return 2; }
cs::String peggle_prompt_text() { return cs::String(std::string()); }
#endif

// ------------------------------------------------------------------------------------------------------------------ image resize (native)
// Same Catmull-Rom filter, weights and rounding as the C# ImageLib.Resize, but in plain C++: the translated C# version took ~12 s for the 2925x1575 Nights
// loading sheet on the Vita (bounds-checked cs::Array accesses in a ~200 M multiply-add loop). Rows are filtered horizontally into a small ring of float
// rows (no whole-image float buffers), then vertically straight into the output.
#include <cmath>
#include <vector>
namespace {
double catmull_rom(double x)
{
    x = std::fabs(x);
    if (x < 1.0) return (1.5 * x - 2.5) * x * x + 1.0;
    if (x < 2.0) return ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;
    return 0.0;
}
struct Weights { std::vector<int> start, off; std::vector<float> w; std::vector<int> len; };
void compute_weights(int srcLen, int dstLen, Weights& o)
{
    double scale = (double)dstLen / (double)srcLen;
    double s2 = scale < 1.0 ? scale : 1.0;
    double support = 2.0 / s2;
    o.start.resize(dstLen); o.off.resize(dstLen); o.len.resize(dstLen);
    for (int i = 0; i < dstLen; i++) {
        double centre = ((double)i + 0.5) / scale - 0.5;
        int a = (int)std::floor(centre - support) + 1;
        int b = (int)std::floor(centre + support);
        int n = b - a + 1;
        size_t base = o.w.size();
        double sum = 0.0;
        std::vector<float> tmp((size_t)n);
        for (int j = a; j <= b; j++) { double v = catmull_rom(((double)j - centre) * s2); tmp[(size_t)(j - a)] = (float)v; sum += v; }
        for (int k = 0; k < n; k++) o.w.push_back((float)((double)tmp[(size_t)k] / sum));
        o.start[i] = a; o.off[i] = (int)base; o.len[i] = n;
    }
}
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
}

static void peggle_resize_bits_impl(const uint32_t* src, int sw, int sh, uint32_t* dst, int dw, int dh);
// r66 (temporary test switch): loader.cfg nights_resize=0 keeps the Nights loading picture (images/pc/nights_loading.png, 2925x1575) at its file size instead of
// enlarging it by about 11% on the CPU (3.6 s on the Vita); the GPU texture is then drawn as if it were the enlarged size (see gfx_new_scaled_texture).
int g_nights_resize = 0;   // 0 (default): the Nights loading picture is not enlarged on the CPU, the GPU scales it (saves ~4 s of black screen); loader.cfg nights_resize=1 turns the CPU resize back on
bool peggle_skip_resize(int sw, int sh, int dw, int dh)
{
    if (sw != 2925 || sh != 1575 || dw <= sw || dh <= sh) return false;
    PPROF("nights loading picture: nights_resize=%d -> %s (file %dx%d, game layout %dx%d)\n", g_nights_resize, g_nights_resize ? "resizing on the CPU" : "resize skipped, GPU scales it", sw, sh, dw, dh);
    return g_nights_resize == 0;
}

void peggle_resize_bits(const uint32_t* src, int sw, int sh, uint32_t* dst, int dw, int dh)
{
    const unsigned long long t0 = peggle_prof_us();   // r66 profiler: time the big resizes (the Nights loading picture)
    peggle_resize_bits_impl(src, sw, sh, dst, dw, dh);
    if ((long long)dw * dh >= 1000000) PPROF("resize %dx%d -> %dx%d took %llu ms (%s)\n", sw, sh, dw, dh, (peggle_prof_us() - t0) / 1000, g_lastLoad.c_str());
}
static void peggle_resize_bits_impl(const uint32_t* src, int sw, int sh, uint32_t* dst, int dw, int dh)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    Weights wx, wy;
    compute_weights(sw, dw, wx);
    compute_weights(sh, dh, wy);
    int ring = 2;
    for (int y = 0; y < dh; y++) if (wy.len[y] + 1 > ring) ring = wy.len[y] + 1;
    std::vector<const float*> rp((size_t)ring);
    std::vector<float> rows((size_t)ring * dw * 4);
    std::vector<int> rowSrc((size_t)ring, -1);
    for (int n = 0; n < dh; n++) {
        const float* wv = &wy.w[(size_t)wy.off[n]];
        int taps = wy.len[n];
        for (int t = 0; t < taps; t++) {
            int sy = clampi(wy.start[n] + t, 0, sh - 1);
            int slot = sy % ring;
            if (rowSrc[(size_t)slot] == sy) continue;
            rowSrc[(size_t)slot] = sy;
            float* d = &rows[(size_t)slot * dw * 4];
            const uint32_t* srow = src + (size_t)sy * sw;
            for (int k = 0; k < dw; k++) {
                const float* wk = &wx.w[(size_t)wx.off[k]];
                int a = wx.start[k], len = wx.len[k];
                float fr = 0, fg = 0, fb = 0, fa = 0;
                if (a >= 0 && a + len <= sw) {
                    for (int l = 0; l < len; l++) { uint32_t px = srow[a + l]; float w = wk[l]; fr += (float)(px & 0xFF) * w; fg += (float)((px >> 8) & 0xFF) * w; fb += (float)((px >> 16) & 0xFF) * w; fa += (float)(px >> 24) * w; }
                } else {
                    for (int l = 0; l < len; l++) { uint32_t px = srow[clampi(a + l, 0, sw - 1)]; float w = wk[l]; fr += (float)(px & 0xFF) * w; fg += (float)((px >> 8) & 0xFF) * w; fb += (float)((px >> 16) & 0xFF) * w; fa += (float)(px >> 24) * w; }
                }
                d[k * 4] = fr; d[k * 4 + 1] = fg; d[k * 4 + 2] = fb; d[k * 4 + 3] = fa;
            }
        }
        uint32_t* orow = dst + (size_t)n * dw;
        for (int t = 0; t < taps; t++) rp[(size_t)t] = &rows[(size_t)(clampi(wy.start[n] + t, 0, sh - 1) % ring) * dw * 4];
        for (int x = 0; x < dw; x++) {
            float ar = 0, ag = 0, ab = 0, aa = 0;
            for (int t = 0; t < taps; t++) { const float* s = rp[(size_t)t] + x * 4; float w = wv[t]; ar += s[0] * w; ag += s[1] * w; ab += s[2] * w; aa += s[3] * w; }
            int ia = clampi((int)(aa + 0.5f), 0, 255);
            int ir = clampi((int)(ar + 0.5f), 0, ia), ig = clampi((int)(ag + 0.5f), 0, ia), ib = clampi((int)(ab + 0.5f), 0, ia);
            orow[x] = ((uint32_t)ia << 24) | ((uint32_t)ib << 16) | ((uint32_t)ig << 8) | (uint32_t)ir;
        }
    }
}


// ------------------------------------------------------------------------------------------------------------------ loader thread
// Thread.Start() on an IsBackground thread (the resource loader) runs here as a real Vita thread; see xna_shim / vita_gfx.cpp for how its texture
// calls are deferred to the main thread. loader.cfg "threaded_load=0" (peggle_main.cpp) switches back to the old time-sliced loader.
extern int g_threaded_load;
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#include <functional>
namespace {
int loader_entry(SceSize, void* argp)
{
    std::function<void()>* job = *(std::function<void()>**)argp;
    try { (*job)(); }
    catch (cs::Exception& e) { std::fprintf(stderr, "[loader] exception on the loader thread: %s\n", e.Message_.IsNull() ? "(none)" : e.Message_.c_str()); std::fflush(stderr); }
    catch (std::exception& e) { std::fprintf(stderr, "[loader] exception on the loader thread: %s\n", e.what()); std::fflush(stderr); }
    catch (...) { std::fprintf(stderr, "[loader] unknown exception on the loader thread\n"); std::fflush(stderr); }
    delete job;
    return sceKernelExitDeleteThread(0);
}
bool spawn_loader(std::function<void()>* job)
{
    SceUID t = sceKernelCreateThread("peggle_loader", loader_entry, 0xA8, 1024 * 1024, 0, 0, NULL);
    if (t < 0) { std::fprintf(stderr, "[loader] could not create the loader thread (0x%08x), loading in time slices instead\n", (unsigned)t); std::fflush(stderr); return false; }
    ZLOG("[loader] loader thread started\n");
    sceKernelStartThread(t, sizeof(job), &job);
    return true;
}
}
// hook install must happen after read_cfg(): called from peggle_main.cpp
void peggle_install_loader_hook() { if (g_threaded_load) cs::Thread::SpawnHook() = spawn_loader; }
#else
void peggle_install_loader_hook() {}
#endif
bool peggle_threaded_loading() { return g_threaded_load != 0 && cs::Thread::SpawnHook() != nullptr; }
// called by the loader thread when it has queued its last texture: wait until the main thread has uploaded them all
void peggle_wait_uploads()
{
#ifdef __vita__
    {
        const unsigned long long w0 = peggle_prof_us(); const int pend = gfx_pending_jobs();
        while (gfx_pending_jobs() > 0) sceKernelDelayThread(5000);
        const unsigned long long wUs = peggle_prof_us() - w0;
        g_prof_wait_us += wUs; g_prof_waits++;
        PPROF("loader WaitUploads: waited %llu ms for %d queued GL jobs, t=%u ms\n", wUs / 1000, pend, peggle_prof_ms());
    }
#endif
#ifndef PEGGLE_RELEASE
    peggle_dump_live_pixels();   // debug: which decoded buffers are still alive once the background load has finished
#endif
}

// ---------------------------------------------------------------------------------------------------------------------------------------------
// Pixel loops of ImageFileLoader (premultiply, alpha-mask merge, atlas edge extrusion). Same results as the C# they replace.
namespace {
struct PixelTimer {   // "[time]" lines for the big sheets, to show where a screen change spends its time
    const char* what; int n; unsigned long long t0;
    PixelTimer(const char* w, int count) : what(w), n(count), t0(now_us()) {}
    ~PixelTimer() { if (n >= kCacheMinPixels) { ZLOG("[time] %s %u ms\n", what, ms_since(t0)); } }
};
}
void peggle_premultiply(uint32_t* p, int n, bool pre)
{
    PixelTimer timer(pre ? "premultiply" : "unpremultiply", n);
    if (pre) {
        for (int i = 0; i < n; i++) {
            uint32_t v = p[i], a = v >> 24;
            if (a == 255) continue;
            if (a == 0) { p[i] = 0; continue; }   // large parts of the UI sheets are empty
            uint32_t b = (v & 0xFF) * a / 255, g = ((v >> 8) & 0xFF) * a / 255, r = ((v >> 16) & 0xFF) * a / 255;
            p[i] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    } else {
        // the Vita CPU divides in software: x / a == (x * ceil(2^24 / a)) >> 24 for every x < 2^16 and a < 256
        uint32_t recip[256];
        recip[0] = 0;
        for (uint32_t d = 1; d < 256; d++) recip[d] = ((1u << 24) + d - 1) / d;
        for (int i = 0; i < n; i++) {
            uint32_t v = p[i], a = v >> 24;
            if (a == 255 || a == 0) continue;
            const uint64_t q = recip[a];
            uint32_t b = (uint32_t)((((v & 0xFF) * 255 + a / 2) * q) >> 24), g = (uint32_t)(((((v >> 8) & 0xFF) * 255 + a / 2) * q) >> 24), r = (uint32_t)(((((v >> 16) & 0xFF) * 255 + a / 2) * q) >> 24);
            if (b > 255) b = 255; if (g > 255) g = 255; if (r > 255) r = 255;
            p[i] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

void peggle_merge_alpha(uint32_t* c, const uint32_t* a, int n)
{
    PixelTimer timer("alpha mask", n);
    for (int i = 0; i < n; i++) c[i] = (c[i] & 0xFFFFFF) | ((a[i] & 0xFF) << 24);
}

// rects: count x {left, top, right, bottom}. One byte per pixel: 0 free, 1 inside a rect, 2 gutter pixel claimed by exactly one rect, 3 claimed by two (left untouched).
void peggle_extrude_edges(uint32_t* pixels, int w, int h, const int* rects, int count)
{
    if (w <= 0 || h <= 0) return;
    PixelTimer timer("edge extrude", (int)((long long)w * h));
    std::vector<uint8_t> map((size_t)w * h, 0);
    for (int k = 0; k < count; k++) {
        int t = rects[k * 4 + 1] > 0 ? rects[k * 4 + 1] : 0, b = rects[k * 4 + 3] < h ? rects[k * 4 + 3] : h;
        int l = rects[k * 4] > 0 ? rects[k * 4] : 0, r = rects[k * 4 + 2] < w ? rects[k * 4 + 2] : w;
        for (int y = t; y < b; y++) std::memset(&map[(size_t)y * w + l], 1, r > l ? (size_t)(r - l) : 0);
    }
    // pass 1: claim the one-pixel gutter around every rect; a pixel wanted by two rects is left alone
    for (int k = 0; k < count; k++) {
        int L = rects[k * 4], T = rects[k * 4 + 1], R = rects[k * 4 + 2], B = rects[k * 4 + 3];
        if (R - L <= 0 || B - T <= 0) continue;
        for (int y = T - 1; y <= B; y++) for (int x = L - 1; x <= R; x++) {
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            if (!(x < L || x >= R || y < T || y >= B)) continue;
            uint8_t& m = map[(size_t)y * w + x];
            if (m == 0) m = 2; else if (m == 2) m = 3;
        }
    }
    // pass 2: copy the nearest edge pixel of the owning rect into every singly-claimed gutter pixel
    for (int k = 0; k < count; k++) {
        int L = rects[k * 4], T = rects[k * 4 + 1], R = rects[k * 4 + 2], B = rects[k * 4 + 3];
        if (R - L <= 0 || B - T <= 0) continue;
        for (int y = T - 1; y <= B; y++) for (int x = L - 1; x <= R; x++) {
            if (x < 0 || y < 0 || x >= w || y >= h) continue;
            if (!(x < L || x >= R || y < T || y >= B)) continue;
            size_t n = (size_t)y * w + x;
            if (map[n] != 2) continue;
            int cx = x < L ? L : (x > R - 1 ? R - 1 : x), cy = y < T ? T : (y > B - 1 ? B - 1 : y);
            pixels[n] = pixels[(size_t)cy * w + cx];
        }
    }
}

#ifdef __vita__
#include <psp2/rtc.h>
// local time minus UTC, in seconds, from the Vita's own system clock settings (time zone + daylight saving)
int peggle_local_utc_offset_seconds()
{
    SceRtcTick utc, loc;
    if (sceRtcGetCurrentTick(&utc) < 0) return 0;
    if (sceRtcConvertUtcToLocalTime(&utc, &loc) < 0) return 0;
    return (int)(((long long)loc.tick - (long long)utc.tick) / 1000000ll);
}
#endif
