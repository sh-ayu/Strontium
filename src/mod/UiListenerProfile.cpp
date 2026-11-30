// Strontium - /stro uiprofile: times every BeforeUIRenderEvent / AfterUIRenderEvent listener.
//
// For a few seconds each listener is replaced by a wrapper that calls it and measures the time.
// The wrapper is added before the original is removed (and the original is re-added before the
// wrapper is removed), so the event never has zero listeners. The original keeps its listener id,
// so its position among the other listeners is the same once restored. Game thread only.

#include "mod/UiListenerProfile.hpp"
#include "mod/Runtime.hpp"

#include <ll/api/event/EventBus.h>
#include <ll/api/event/Listener.h>
#include <ll/api/event/ListenerBase.h>
#include <ll/api/event/render/UIRenderEvent.h>
#include <ll/api/mod/Mod.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace sr {
namespace {

using namespace ll::event;
using Clock = std::chrono::steady_clock;

class TimedListener final : public ListenerBase {
public:
    TimedListener(ListenerPtr inner)
    : ListenerBase(inner->getPriority(), inner->modPtr),
      mInner(std::move(inner)) {}

    void call(Event& event) override {
        InFlight guard;
        auto const start = Clock::now();
        struct Charge {
            TimedListener& self;
            Clock::time_point start;
            ~Charge() {
                self.mNs += static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count()
                );
                ++self.mCalls;
            }
        } charge{*this, start};
        mInner->call(event);
    }

    ListenerPtr const& inner() const { return mInner; }
    std::uint64_t ns() const { return mNs; }
    std::uint64_t calls() const { return mCalls; }

private:
    ListenerPtr mInner;
    std::uint64_t mNs = 0;
    std::uint64_t mCalls = 0;
};

struct Entry {
    std::shared_ptr<TimedListener> wrapper;
    EventIdView eventId;
    char const* eventName;
};

std::vector<Entry> gEntries;
std::uint64_t gStartFrame = 0;

std::string modNameOf(ListenerBase const& listener) {
    if (auto mod = listener.modPtr.lock()) return mod->getName();
    return "(unknown)";
}

char const* priorityName(EventPriority priority) {
    switch (priority) {
    case EventPriority::Highest: return "Highest";
    case EventPriority::High: return "High";
    case EventPriority::Normal: return "Normal";
    case EventPriority::Low: return "Low";
    case EventPriority::Lowest: return "Lowest";
    }
    return "?";
}

} // namespace

bool uiProfileRunning() { return !gEntries.empty(); }

std::size_t startUiProfile() {
    if (uiProfileRunning()) return 0;
    auto& bus = EventBus::getInstance();
    // Listener ids are handed out in order; a throwaway listener gives the current upper bound.
    auto probe = bus.emplaceListener<AfterUIRenderEvent>([](AfterUIRenderEvent&) {});
    if (!probe) return 0;
    ListenerId const maxId = probe->getId();
    bus.removeListener<AfterUIRenderEvent>(probe);

    struct Kind {
        EventIdView id;
        char const* name;
    };
    Kind const kinds[] = {{getEventId<BeforeUIRenderEvent>, "Before"}, {getEventId<AfterUIRenderEvent>, "After"}};
    for (ListenerId id = 1; id < maxId; ++id) {
        ListenerPtr listener;
        for (auto const& kind : kinds) {
            if (!bus.hasListener(id, kind.id)) continue;
            if (!listener) listener = bus.getListener(id);
            if (!listener) break;
            auto wrapper = std::make_shared<TimedListener>(listener);
            if (!bus.addListener(wrapper, kind.id)) continue;
            if (!bus.removeListener(listener, kind.id)) {
                bus.removeListener(wrapper, kind.id);
                continue;
            }
            gEntries.push_back({std::move(wrapper), kind.id, kind.name});
        }
    }
    gStartFrame = runtime().frame.load(std::memory_order_relaxed);
    return gEntries.size();
}

std::vector<std::string> stopUiProfile() {
    std::vector<std::string> lines;
    if (!uiProfileRunning()) return lines;
    auto& bus = EventBus::getInstance();
    std::uint64_t const frames =
        std::max<std::uint64_t>(1, runtime().frame.load(std::memory_order_relaxed) - gStartFrame);

    struct Row {
        std::string text;
        std::uint64_t ns;
    };
    std::vector<Row> rows;
    std::uint64_t totalNs = 0;
    for (auto& entry : gEntries) {
        auto const& original = entry.wrapper->inner();
        // Put the original back first, then remove the wrapper. If the owning mod went away in
        // the meantime (its listeners, including the wrapper, were removed), nothing is re-added.
        if (bus.hasListener(entry.wrapper->getId(), entry.eventId)) {
            bus.addListener(original, entry.eventId);
            bus.removeListener(entry.wrapper, entry.eventId);
        }
        totalNs += entry.wrapper->ns();
        char buffer[256];
        std::snprintf(
            buffer,
            sizeof buffer,
            "%s (%s, %s): %.2f ms/frame, %.1f calls/frame",
            modNameOf(*original).c_str(),
            entry.eventName,
            priorityName(original->getPriority()),
            entry.wrapper->ns() / 1e6 / static_cast<double>(frames),
            entry.wrapper->calls() / static_cast<double>(frames)
        );
        rows.push_back({buffer, entry.wrapper->ns()});
    }
    gEntries.clear();
    std::sort(rows.begin(), rows.end(), [](Row const& a, Row const& b) { return a.ns > b.ns; });
    char header[128];
    std::snprintf(header, sizeof header, "UI listeners: %.2f ms/frame in total over %llu frames",
                  totalNs / 1e6 / static_cast<double>(frames), static_cast<unsigned long long>(frames));
    lines.push_back(header);
    for (std::size_t i = 0; i < rows.size() && i < 10; ++i) lines.push_back(rows[i].text);
    return lines;
}

} // namespace sr
