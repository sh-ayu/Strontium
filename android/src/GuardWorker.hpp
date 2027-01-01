#pragma once
#include "Settings.hpp"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
namespace mobile {
// The render thread only publishes timestamps. The first candidate waits by drawing normally.
class GuardWorker {
    Guard disk;
    std::mutex gate;
    std::condition_variable wake;
    std::thread worker;
    std::atomic_bool quit{false}, ready{false}, wanted{false};
    std::atomic<int64_t> draw{0}, tick{0};
    static int64_t stamp() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    }
    void loop() {
        using namespace std::chrono_literals;
        try {
            while (!quit) {
                std::unique_lock lock(gate);
                wake.wait_for(lock, 250ms, [&] { return quit || (!ready && wanted); });
                lock.unlock();
                if (quit)
                    break;
                if (!wanted || stamp() - tick.load() > 1200) {
                    ready = false;
                    wanted = false;
                    draw = 0;
                    disk.finish();
                    continue;
                }
                if (!ready) {
                    if (!disk.skip(Clock::now())) {
                        wanted = false;
                        continue;
                    }
                    ready = true;
                } else if (draw.load() != 0) {
                    auto value = Clock::time_point(std::chrono::milliseconds(draw.load()));
                    if (value > disk.last)
                        disk.skip(value);
                    if (disk.passed)
                        break;
                }
            }
            disk.finish();
        } catch (...) {
            ready = false;
        }
    }

  public:
    bool recovery = false;
    void begin(fs::path path) {
        disk.begin(std::move(path));
        recovery = disk.recovery;
        if (!recovery)
            worker = std::thread([this] { loop(); });
    }
    void heartbeat() { tick = stamp(); }
    bool skip() {
        if (recovery || quit || stamp() - tick.load() > 1200)
            return false;
        if (!wanted.exchange(true)) {
            wake.notify_one();
            return false;
        }
        if (!ready)
            return false;
        draw = stamp();
        return true;
    }
    void pause() {
        wanted = false;
        draw = 0;
        wake.notify_one();
    }
    void finish() {
        quit = true;
        wake.notify_one();
        if (worker.joinable())
            worker.join();
    }
    ~GuardWorker() { finish(); }
};
} // namespace mobile
