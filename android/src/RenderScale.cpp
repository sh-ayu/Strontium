#include "RenderScale.hpp"
#include "GlStallProbe.hpp"
#include "World.hpp"
#include <dlfcn.h>
namespace mobile {
namespace {
using Window = void *;
using I = int32_t;
struct Api {
    I (*width)(Window){};
    I (*height)(Window){};
    I (*format)(Window){};
    I (*geometry)(Window, I, I, I){};
    void (*getInteger)(unsigned, I *){};
    void *(*display)(){};
    void *(*surface)(I){};
    unsigned (*query)(void *, void *, I, I *){};
} api;
uintptr_t base{};
bool ready = false;
std::atomic<int> target{FullScale};
// What the game believes, for the window we changed.
std::atomic<Window> ownWindow{};
std::atomic<uint64_t> fullSize{}, realSize{};
std::atomic<void *> viewportNext{}, scissorNext{}, widthNext{}, heightNext{};

std::atomic<void *> blitNext{};
std::atomic<int> changes{}, refused{}, waits{};
// With anti-aliasing the game draws into its own full size target and copies it to the window at the end.
// That target is treated like the window: only its lower left part is used, then copied one to one.
I windowCopy() {
    auto renderer = field<uintptr_t>(base + 0x14415898);
    return renderer ? field<I>(renderer + 0x1d6b38) : 0;
}
struct Mapping {
    bool on{};
    Size full, real;
};
thread_local Mapping mapping; // from the last glViewport. The game always sets one after binding a target.

Size windowSize() {
    Size real;
    auto d = api.display();
    auto s = api.surface(0x3059); // EGL_DRAW
    return d && s && api.query(d, s, 0x3057, &real.w) && api.query(d, s, 0x3056, &real.h) ? real : Size{};
}
void blit(I a, I b, I c, I d, I e, I f, I g, I h, unsigned mask, unsigned filter) {
    auto next = reinterpret_cast<decltype(&blit)>(blitNext.load(std::memory_order_acquire));
    auto full = Size::unpack(fullSize.load(std::memory_order_acquire));
    // Only the copy of the whole picture to the window. Both sides stay equal, as a multisample copy requires.
    if (full.valid() && !a && !b && !e && !f && c == full.w && d == full.h && g == c && h == d) {
        I fb = -1;
        api.getInteger(0x8ca6, &fb);
        if (Size real = fb == 0 ? windowSize() : Size{}; reducedCopy(full, real)) {
            c = g = real.w;
            d = h = real.h;
        }
    }
    next(a, b, c, d, e, f, g, h, mask, filter);
}
void viewport(I x, I y, I w, I h) {
    auto next = reinterpret_cast<void (*)(I, I, I, I)>(viewportNext.load(std::memory_order_acquire));
    mapping.on = false;
    if (auto full = Size::unpack(fullSize.load(std::memory_order_acquire)); full.valid()) {
        I fb = -1;
        api.getInteger(0x8ca6, &fb); // GL_DRAW_FRAMEBUFFER_BINDING
        if (fb == 0 || (fb > 0 && fb == windowCopy()))
            if (Size real = windowSize(); real.valid()) {
                realSize.store(real.pack(), std::memory_order_relaxed);
                mapping = {reducedCopy(full, real), full, real};
            }
    }
    if (!mapping.on) return next(x, y, w, h);
    auto r = scaledRect({x, y, w, h}, mapping.full, mapping.real);
    next(r.x, r.y, r.w, r.h);
}
void scissor(I x, I y, I w, I h) {
    auto next = reinterpret_cast<void (*)(I, I, I, I)>(scissorNext.load(std::memory_order_acquire));
    if (!mapping.on) return next(x, y, w, h);
    auto r = scaledClip({x, y, w, h}, mapping.full, mapping.real);
    next(r.x, r.y, r.w, r.h);
}
// Without these the game would take the reduced size for the screen size after a resume.
I width(Window w) {
    auto next = reinterpret_cast<I (*)(Window)>(widthNext.load(std::memory_order_acquire));
    auto full = Size::unpack(fullSize.load(std::memory_order_acquire));
    return w && w == ownWindow.load(std::memory_order_acquire) && full.valid() ? full.w : next(w);
}
I height(Window w) {
    auto next = reinterpret_cast<I (*)(Window)>(heightNext.load(std::memory_order_acquire));
    auto full = Size::unpack(fullSize.load(std::memory_order_acquire));
    return w && w == ownWindow.load(std::memory_order_acquire) && full.valid() ? full.h : next(w);
}
// The game's own size request. It replaces ours, so the next present has to apply the scale again.
std::atomic<void *> geometryNext{};
std::atomic<Window> gameWindow{};
std::atomic<uint64_t> gameSize{};
std::atomic<unsigned> gameCalls{};
I geometry(Window window, I w, I h, I format) {
    auto next = reinterpret_cast<I (*)(Window, I, I, I)>(geometryNext.load(std::memory_order_acquire));
    auto result = next(window, w, h, format);
    if (!result) {
        gameSize.store(Size{w, h}.pack(), std::memory_order_relaxed);
        gameWindow.store(window, std::memory_order_relaxed);
        gameCalls.fetch_add(1, std::memory_order_release);
    }
    return result;
}
// Import slots of the game only, so other mods keep the real functions.
// Installed on first use and kept: removing them while the buffer is small would break the picture.
struct Import {
    uintptr_t rva;
    void *wrapper;
    std::atomic<void *> *next;
    bool done;
} imports[] = {{0x14096610, reinterpret_cast<void *>(&viewport), &viewportNext, false},
               {0x140966c0, reinterpret_cast<void *>(&scissor), &scissorNext, false},
               {0x140964b8, reinterpret_cast<void *>(&width), &widthNext, false},
               {0x140964c0, reinterpret_cast<void *>(&height), &heightNext, false},
               {0x140e1108, reinterpret_cast<void *>(&geometry), &geometryNext, false},
               {0x144159e0, reinterpret_cast<void *>(&blit), &blitNext, false}};
bool importsReady() {
    for (auto &i : imports) {
        // A missing copy function means that the game cannot use its anti-aliased target either.
        if (!i.done) i.done = (i.next == &blitNext && !field<void *>(base + i.rva)) ||
                              replaceImport(base, i.rva, i.wrapper, *i.next);
        if (!i.done) return false;
    }
    return true;
}
} // namespace

bool installRenderScale(uintptr_t image) {
    if (ready) return true;
    base = image;
    auto android = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    auto egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    auto gles = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    if (!android || !egl || !gles) return false;
    auto get = [](void *lib, const char *name, auto &out) {
        out = reinterpret_cast<std::decay_t<decltype(out)>>(dlsym(lib, name));
        return out != nullptr;
    };
    ready = get(android, "ANativeWindow_getWidth", api.width) && get(android, "ANativeWindow_getHeight", api.height) &&
            get(android, "ANativeWindow_getFormat", api.format) &&
            get(android, "ANativeWindow_setBuffersGeometry", api.geometry) &&
            get(gles, "glGetIntegerv", api.getInteger) && get(egl, "eglGetCurrentDisplay", api.display) &&
            get(egl, "eglGetCurrentSurface", api.surface) && get(egl, "eglQuerySurface", api.query);
    return ready;
}
void setRenderScale(int percent) { target.store(percent, std::memory_order_relaxed); }
ScaleState renderScaleState() {
    return {Size::unpack(fullSize.load(std::memory_order_acquire)), Size::unpack(realSize.load(std::memory_order_relaxed)),
            changes, refused, waits};
}
void applyRenderScale(void *glContext, void *surface) {
    static ScalePlan plan;
    static bool warned = false;
    if (!ready || !glContext || surface) return;
    auto r = running();
    int want = r && !r->scaleGuard.recovery ? target.load(std::memory_order_relaxed) : FullScale;
    if (r && want < FullScale) r->scaleGuard.heartbeat();
    if (want == FullScale && plan.applied == FullScale) return;
    // The game clears its global window when Android takes it away. Its present makes the same check.
    auto window = field<Window>(uintptr_t(glContext) + 0x30);
    if (!window || window != field<Window>(base + 0x143f0708)) return;
    const auto calls = gameCalls.load(std::memory_order_acquire);
    Size now = Size::unpack(gameSize.load(std::memory_order_relaxed));
    if (window != gameWindow.load(std::memory_order_relaxed) || !now.valid())
        now = {api.width(window), api.height(window)}; // before our first change, so still the full size
    if (!now.valid()) return;
    if (plan.sync(window, calls, now)) {
        // The game asks for its functions again together with a new window.
        auto &copy = imports[std::size(imports) - 1];
        copy.done = field<void *>(base + copy.rva) == copy.wrapper;
        fullSize.store(now.pack(), std::memory_order_release);
        ownWindow.store(window, std::memory_order_release);
    }
    // Keeps the crash marker until 30 s were drawn at the reduced size.
    const bool safe = want == FullScale || (r && r->scaleGuard.skip());
    if (!plan.due(want)) return;
    if (!safe) {
        ++waits;
        return;
    }
    if (!importsReady()) {
        if (!warned) ERROR_LOG("Render scale: import slots are busy or unknown");
        warned = true;
        ++waits;
        return;
    }
    auto next = scaledSize(plan.full, want);
    int error = api.geometry(window, next.w, next.h, api.format(window));
    if (error) {
        ++refused;
        ERROR_LOG("Render scale %d%% was refused: %d", want, error);
    } else {
        ++changes;
        LOG("Render scale %d%%: %dx%d -> %dx%d", want, plan.full.w, plan.full.h, next.w, next.h);
    }
    plan.applied = want; // A refused value is not tried again until it changes.
    if (want == FullScale && r) r->scaleGuard.pause();
}
} // namespace mobile
