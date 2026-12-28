#include "media/cleanup.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace media {

namespace {

class Cleaner {
public:
    Cleaner() : thread_([this] { run(); }) {}
    ~Cleaner() {
        {
            std::lock_guard<std::mutex> l(m_);
            quit_ = true;
        }
        cv_.notify_one();
        thread_.join();
    }
    void add(std::function<void()> work) {
        {
            std::lock_guard<std::mutex> l(m_);
            jobs_.push_back(std::move(work));
        }
        cv_.notify_one();
    }

private:
    void run() {
        std::unique_lock<std::mutex> l(m_);
        for (;;) {
            cv_.wait(l, [this] { return quit_ || !jobs_.empty(); });
            if (jobs_.empty()) return;
            auto work = std::move(jobs_.front());
            jobs_.pop_front();
            l.unlock();
            work();
            work = nullptr;
            l.lock();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool quit_ = false;
    std::thread thread_;       // sist, så att resten finns när den startar
};

}

void clean_up_later(std::function<void()> work) {
    static Cleaner cleaner;
    cleaner.add(std::move(work));
}

}
