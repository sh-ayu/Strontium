#include "World.hpp"
#include "GlStall.hpp"
#include "DrawProfile.hpp"
#include "GlStallProbe.hpp"
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
// No detours and no added GL calls. Table entries are replaced while recording and put back afterwards.
namespace mobile {
namespace {
using namespace gl_stall;
using U = uint32_t;
using I = int32_t;
using S = intptr_t;
using P = void *;
enum : unsigned {
#define GL_SLOT(name, rva, source, kind, a, b, ...) Id_##name,
#include "GlSlots.inc"
#undef GL_SLOT
};
static_assert(Gap == DrawCounters{}.calls.size());
enum class Kind { Vertex, Uniform, TextureChange, Pipeline, ArrayBind, Draw, Bind, Target, Clear, Buffer, Texture, Read, Delete, Program, Flush, Swap, Blit, Compute, Query };

std::mutex dataMutex, installMutex;
Data data;
DrawProfile totals;
std::atomic_bool recording{};
std::atomic<uint32_t> frameId{};
uintptr_t image{};
constexpr uintptr_t ImageEnd = 0x147d8270;
std::string installed;

int64_t wallNow() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
struct Thread {
    int64_t snapWall{}, snapCpu{}, lastEnd{}, swap{};
    uint32_t frame{}, index{}, draws{}, target{};
    bool submitting{};
    MeshTrace mesh;
    UniformTrace trace;
    DrawState state;
    DrawFrame profile;
    void snap(int64_t now) {
        snapWall = now;
        snapCpu = cpuNow();
    }
    // Time off the CPU since the last snapshot, limited to the call itself.
    int64_t off(int64_t now, int64_t wall) const {
        return std::clamp<int64_t>((now - snapWall) - (cpuNow() - snapCpu), 0, wall);
    }
};
thread_local Thread thread;

uint32_t offset(P address) {
    auto p = uintptr_t(address);
    return p >= image && p < image + ImageEnd ? uint32_t(p - image) : 0;
}
void store(Slow const &s) noexcept {
    std::lock_guard lock(dataMutex);
    if (recording) data.add(s);
}
int64_t enter(P caller) noexcept {
    auto &t = thread;
    auto now = wallNow();
    if (t.submitting && t.lastEnd && now - t.lastEnd >= Threshold) {
        auto wall = now - t.lastEnd;
        store({t.lastEnd, wall, t.off(now, wall), offset(caller), 0, 0, t.target, t.frame, t.index, gettid(),
               uint16_t(Gap)});
        t.snap(now);
    } else if (now - t.snapWall >= 500000)
        t.snap(now);
    return now;
}
template <class T> uint32_t number(T v) {
    if constexpr (std::is_pointer_v<T>) return uint32_t(uintptr_t(v));
    else return uint32_t(v);
}
template <unsigned Id, Kind K, int A, int B, class F> struct Wrap;
template <unsigned Id, Kind K, int A, int B, class R, class... Args> struct Wrap<Id, K, A, B, R(Args...)> {
    static inline std::atomic<R (*)(Args...)> original{};
    static void leave(int64_t start, P caller, Args... args) noexcept {
        auto &t = thread;
        auto now = wallNow();
        ++t.index;
        if (t.submitting) {
            uint32_t v[]{number(args)..., 0};
            auto &m = t.mesh;
            if constexpr (Id == Id_glBindVertexArray || Id == Id_glDeleteBuffers) m = {};
            else if constexpr (Id == Id_glBindBuffer) {
                if (v[0] == 0x8893) m.ebo = v[1];
            } else if constexpr (Id == Id_glVertexAttribPointer) {
                uintptr_t a[]{uintptr_t(args)...};
                if (offset(caller) == 0x135f4210 && v[1] == 4 && v[2] == 0x1406 && !v[3])
                    m.stream.attribute(v[0], t.state.array, v[4], a[5]);
                else { m.vertex = true; m.seenVertex = t.state.array && t.state.array != UINT32_MAX; }
            } else if constexpr (Id == Id_glVertexAttribDivisor) {
                if (v[1] == 1 && v[0] < 32 && m.stream.pending == (1u << v[0])) m.stream.pending = 0;
                else m.vertex = true;
            } else if constexpr (K == Kind::Vertex) m.vertex = true;
            else if constexpr (K == Kind::Uniform) {
                m.uniform = true;
                static_assert(Id_glUniform1iv - Id_glUniformMatrix4fv == 4);
                constexpr unsigned kind = Id - Id_glUniformMatrix4fv;
                uintptr_t a[]{uintptr_t(args)...};
                const void *ptr = &v[1];
                if constexpr (kind != 3) ptr = reinterpret_cast<const void *>(a[sizeof...(Args)-1]);
                t.trace.observe(t.profile.uniforms, kind, t.state.program, v[0],
                                kind == 3 ? 1 : v[1], ptr, kind < 2 && v[2] != 0, offset(caller), t.index);
            }
            else if constexpr (K == Kind::TextureChange) m.texture = true;
            else if constexpr (K != Kind::Draw) m.pipeline = true;
            if constexpr (K == Kind::Draw) {
                auto before = t.profile.mesh.same;
                ++t.draws;
                constexpr bool instanced = Id == Id_glDrawElementsInstanced || Id == Id_glDrawArraysInstanced;
                uintptr_t raw[]{uintptr_t(args)..., 0};
                constexpr bool indirect = Id == Id_glDrawArraysIndirect || Id == Id_glDrawElementsIndirect;
                if constexpr (Id == Id_glDrawElementsInstanced)
                    m.draw(t.profile.mesh, {raw[3], offset(caller), t.state.fb, t.state.program,
                                            m.ebo, v[2], v[1], v[0]}, v[4]);
                else { m.valid = false; m.stream = {}; }
                t.trace.finish(t.profile.uniforms, before != t.profile.mesh.same);
                t.profile.record({Id, offset(caller), t.state.fb, t.state.program,
                               indirect ? DrawState::unknown : v[A], v[0],
                               indirect ? DrawState::unknown : instanced ? v[B] : 1},
                               Id == Id_glDrawElementsInstanced ? raw[3] : 0,
                               Id == Id_glDrawElementsInstanced ? v[2] : 0, t.state.array);
            } else if constexpr (Id == Id_glUseProgram || Id == Id_glLinkProgram) {
                t.trace.invalidate();
                if constexpr (Id == Id_glUseProgram) t.state.program = v[0];
            }
            else if constexpr (K == Kind::Bind) t.state.framebuffer(v[0], v[1]);
            else if constexpr (K == Kind::ArrayBind) t.state.buffer(t.profile, v[0], v[1]);
            else if constexpr (Id == Id_glDeleteBuffers) t.state.array = DrawState::unknown;
            else if constexpr (Id == Id_glDeleteFramebuffers) t.state.fb = DrawState::unknown;
        }
        if constexpr (K == Kind::Swap) t.swap += now - start;
        if (now - start >= Threshold) {
            uint32_t values[sizeof...(Args) + 1]{number(args)...};
            store({start, now - start, t.off(now, now - start), offset(caller), A < 0 ? 0 : values[A < 0 ? 0 : A],
                   B < 0 ? 0 : values[B < 0 ? 0 : B], t.target, t.frame, t.index, gettid(), uint16_t(Id)});
            t.snap(now);
        }
        if constexpr (K == Kind::Bind) {
            uint32_t values[]{number(args)...};
            t.target = values[1];
        }
        t.lastEnd = now;
    }
    static R call(Args... args) {
        auto fn = original.load(std::memory_order_acquire);
        if (!recording.load(std::memory_order_relaxed)) return fn(args...);
        auto caller = __builtin_return_address(0);
        auto start = enter(caller);
        if constexpr (std::is_void_v<R>) {
            fn(args...);
            leave(start, caller, args...);
        } else {
            R result = fn(args...);
            leave(start, caller, args...);
            return result;
        }
    }
};
// RendererContextGL::submit, reached only through the renderer vtable.
using SubmitFn = void (*)(P, P, P, P);
std::atomic<SubmitFn> submitOriginal{};
void submit(P renderer, P frame, P clear, P text) {
    auto fn = submitOriginal.load(std::memory_order_acquire);
    if (!recording.load(std::memory_order_relaxed)) return fn(renderer, frame, clear, text);
    auto &t = thread;
    Frame f;
    f.swap = t.swap;
    f.start = wallNow();
    t.index = t.draws = t.target = 0;
    t.swap = 0;
    t.mesh = {};
    t.trace.invalidate();
    t.trace.finish(t.profile.uniforms, false);
    t.state = {};
    static_cast<DrawCounters &>(t.profile) = {};
    t.profile.used = 0;
    t.snap(f.start);
    t.frame = f.id = ++frameId;
    t.lastEnd = f.start;
    t.submitting = true;
    auto cpu = t.snapCpu;
    fn(renderer, frame, clear, text);
    auto end = wallNow();
    if (end - t.lastEnd >= Threshold)
        store({t.lastEnd, end - t.lastEnd, t.off(end, end - t.lastEnd), 0, 0, 0, t.target, t.frame, t.index, gettid(),
               uint16_t(Gap)});
    t.submitting = false;
    f.wall = end - f.start;
    f.off = std::clamp<int64_t>(f.wall - (cpuNow() - cpu), 0, f.wall);
    f.calls = t.index;
    f.draws = t.draws;
    // bgfx::Stats at Frame+0xe7cde0, written at 0x135f5b60..84. The flag at 0x135f1a48 enables the GPU timer.
    auto p = uintptr_t(frame);
    if (field<unsigned char>(uintptr_t(renderer) + 0x1d6b1e) && field<int64_t>(p + 0xe7ce18) == 1000000000) {
        f.gpuBegin = field<uint64_t>(p + 0xe7ce08);
        f.gpuEnd = field<uint64_t>(p + 0xe7ce10);
        if (f.gpuEnd < f.gpuBegin) f.gpuBegin = f.gpuEnd = 0;
    }
    if (auto hz = field<int64_t>(p + 0xe7ce00); hz == 1000000000) {
        f.waitRender = field<int64_t>(p + 0xe7ce38);
        f.waitSubmit = field<int64_t>(p + 0xe7ce40);
    }
    std::lock_guard lock(dataMutex);
    if (recording && data.frames.size() < Data::MaxFrames) {
        data.add(f);
        totals.merge(t.profile);
    } else if (recording) ++data.dropped;
}

struct Slot {
    const char *name;
    uintptr_t rva;
    bool protectedPage;
    P wrapper;
    P (*exchange)(P);
    P saved{};
};
template <class W, class F> P setOriginal(P p) {
    W::original.store(reinterpret_cast<F *>(p), std::memory_order_release);
    return p;
}
constexpr bool PLT = true, PROC = false;
Slot slots[] = {
#define GL_SLOT(name, rva, source, kind, a, b, ...)                                                                \
    {#name, rva, source, reinterpret_cast<P>(&Wrap<Id_##name, Kind::kind, a, b, __VA_ARGS__>::call),               \
     &setOriginal<Wrap<Id_##name, Kind::kind, a, b, __VA_ARGS__>, __VA_ARGS__>},
#include "GlSlots.inc"
#undef GL_SLOT
    {"submit", 0x14026da8, true, reinterpret_cast<P>(&submit),
     [](P p) { submitOriginal.store(reinterpret_cast<SubmitFn>(p), std::memory_order_release); return p; }}};

bool writable(uintptr_t address) {
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long a = 0, b = 0;
        char mode[5]{};
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &a, &b, mode) == 3 && address >= a && address < b)
            return mode[1] == 'w';
    }
    return false;
}
bool replace(Slot const &slot, P expected, P value) {
    auto target = reinterpret_cast<P *>(image + slot.rva);
    const auto size = uintptr_t(sysconf(_SC_PAGESIZE));
    auto page = reinterpret_cast<P>(uintptr_t(target) & ~(size - 1));
    const bool open = slot.protectedPage && !writable(uintptr_t(target));
    if (open && mprotect(page, size, PROT_READ | PROT_WRITE)) return false;
    bool done = __atomic_compare_exchange_n(target, &expected, value, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    if (open) mprotect(page, size, PROT_READ);
    return done;
}
// Kept apart from the slots above, which are only for a diagnosis. Both never run at the same time.
ViewportLog viewports;
std::atomic<void (*)(I, I, I, I)> viewportOriginal{};
void viewport(I x, I y, I w, I h) {
    viewportOriginal.load(std::memory_order_acquire)(x, y, w, h);
    if (auto side = benchSide.load(std::memory_order_relaxed)) {
        std::lock_guard lock(dataMutex);
        viewports.add(side, w, h);
    }
}
// JUMP_SLOT of glViewport. Checked against the binary by scripts/check_gl_slots.py.
Slot viewportSlot{"glViewport", 0x14096610, true, reinterpret_cast<P>(&viewport), [](P p) {
                      viewportOriginal.store(reinterpret_cast<void (*)(I, I, I, I)>(p), std::memory_order_release);
                      return p;
                  }};
void restoreViewport() {
    if (!viewportSlot.saved) return;
    // Leave the entry alone if another mod replaced it. Our wrapper then only passes through.
    if (!replace(viewportSlot, viewportSlot.wrapper, viewportSlot.saved)) ERROR_LOG("glViewport was not restored");
    viewportSlot.saved = nullptr;
}
} // namespace

bool beginViewports(uintptr_t base) {
    std::lock_guard lock(installMutex);
    restoreViewport();
    image = base;
    {
        std::lock_guard state(dataMutex);
        viewports = {};
    }
    P now{};
    Dl_info info{};
    if (!read(base + viewportSlot.rva, now) || !now || !dladdr(now, &info) || now == viewportSlot.wrapper) return false;
    viewportSlot.exchange(now);
    viewportSlot.saved = now;
    if (replace(viewportSlot, now, viewportSlot.wrapper)) return true;
    viewportSlot.saved = nullptr;
    return false;
}
void endViewports() {
    benchSide = 0;
    std::lock_guard lock(installMutex);
    restoreViewport();
}
ViewportLog viewportLog() {
    std::lock_guard lock(dataMutex);
    return viewports;
}

bool replaceImport(uintptr_t base, uintptr_t rva, void *wrapper, std::atomic<void *> &next) {
    std::lock_guard lock(installMutex);
    // The recordings put their saved pointers back, which would drop or loop a wrapper added in between.
    if (viewportSlot.saved || std::any_of(std::begin(slots), std::end(slots), [](auto &s) { return s.saved; }))
        return false;
    image = base;
    Slot slot{"import", rva, true, wrapper, nullptr};
    P now{};
    Dl_info info{};
    if (!read(base + rva, now) || !now || !dladdr(now, &info)) return false;
    if (now == wrapper) return true;
    next.store(now, std::memory_order_release);
    return replace(slot, now, wrapper);
}
std::string beginGlStall(uintptr_t base) {
    endGlStall();
    std::lock_guard lock(installMutex);
    image = base;
    installed.clear();
    std::string skipped;
    unsigned count = 0;
    for (auto &slot : slots) {
        P now{};
        Dl_info info{};
        // A pointer outside a loaded library means that the layout is not what we expect.
        if (!read(base + slot.rva, now) || !now || !dladdr(now, &info) || now == slot.wrapper) {
            skipped += std::string(" ") + slot.name;
            continue;
        }
        if (!std::strcmp(slot.name, "submit") && uintptr_t(now) != base + 0x135f1668) {
            skipped += " submit(changed)";
            continue;
        }
        slot.exchange(now);
        slot.saved = now;
        if (replace(slot, now, slot.wrapper)) ++count;
        else {
            slot.saved = nullptr;
            skipped += std::string(" ") + slot.name;
        }
    }
    {
        std::lock_guard state(dataMutex);
        data = {};
        totals = DrawProfile();
        data.reserve();
        recording = true;
    }
    timespec boot{};
    clock_gettime(CLOCK_BOOTTIME, &boot);
    // Perfetto uses BOOTTIME. Rows use the steady clock.
    installed = "glStall slots=" + std::to_string(count) + "/" + std::to_string(std::size(slots)) +
                " skipped=[" + skipped + " ] bootMinusSteadyUs=" +
                std::to_string((int64_t(boot.tv_sec) * 1000000000 + boot.tv_nsec - wallNow()) / 1000);
    LOG("%s", installed.c_str());
    return installed;
}
void endGlStall() {
    std::lock_guard lock(installMutex);
    recording = false;
    for (auto &slot : slots)
        if (slot.saved) {
            // Leave the entry alone if another mod replaced it. Our wrapper then only passes through.
            if (!replace(slot, slot.wrapper, slot.saved)) ERROR_LOG("glStall: %s was not restored", slot.name);
            slot.saved = nullptr;
        }
}
std::string glStallReport(std::vector<std::string> &out) {
    endGlStall();
    Data finished;
    DrawProfile profile;
    {
        std::lock_guard lock(dataMutex);
        std::swap(finished, data);
        std::swap(profile, totals);
    }
    if (finished.frames.empty() && finished.slow.empty()) return {};
    out = rows(finished);
    profile.emit(out, names);
    out.push_back(profile.mesh.line());
    out.push_back(profile.uniforms.line());
    return installed + "\n" + summary(finished);
}
} // namespace mobile
