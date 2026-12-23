// One piece of work on a background thread, with what a window needs to
// show it: progress, a label, a way to cancel, and how it ended.
//
// Written out by hand in several places before, each with its own
// future, flags and teardown order; two bugs came of a worker outliving
// the state it used. Here the future is the last member, so it is
// destroyed first, and its destructor waits for the worker while
// everything the worker touches is still alive.

#pragma once

#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <string>

namespace background {

class Job {
public:
    using Report = std::function<void(int done, int total,
                                      const std::string &label)>;
    // The work reports through the first argument and should give up
    // (by throwing anything) soon after the second becomes true.
    using Work = std::function<void(const Report &,
                                    const std::atomic<bool> *cancel)>;

    std::atomic<bool> cancel{false};

    Job() = default;
    Job(const Job &) = delete;
    Job &operator=(const Job &) = delete;
    // Leaving by an exception must not wait out a whole render: ask the
    // worker to stop, then (the future's destructor) wait for it.
    ~Job() { cancel = true; }

    // Start `work`. One at a time: the last must have been taken.
    // `cancelled` is what take() returns when the work gave up after
    // cancel was set.
    void start(Work work, std::string cancelled) {
        cancel = false;
        done_ = total_ = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            label_.clear();
        }
        result_ = std::async(
            std::launch::async,
            [this, work = std::move(work),
             cancelled = std::move(cancelled)]() -> std::string {
                try {
                    work(
                        [this](int d, int t, const std::string &l) {
                            done_ = d;
                            total_ = t;
                            std::lock_guard<std::mutex> lock(mutex_);
                            label_ = l;
                        },
                        &cancel);
                } catch (const std::exception &e) {
                    return cancel ? cancelled : std::string(e.what());
                } catch (...) {
                    return cancel ? cancelled
                                  : std::string("Unknown failure.");
                }
                return std::string();
            });
    }

    // Started and not yet taken.
    bool pending() const { return result_.valid(); }
    bool running() const {
        return result_.valid() &&
               result_.wait_for(std::chrono::seconds(0)) !=
                   std::future_status::ready;
    }
    // Ended, and its outcome not yet taken.
    bool finished() const { return result_.valid() && !running(); }
    // How it ended: empty for success, else what to tell the user.
    // Waits if it is still running.
    std::string take() { return result_.get(); }
    void wait() const {
        if (result_.valid())
            result_.wait();
    }

    int done() const { return done_; }
    int total() const { return total_; }
    std::string label() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return label_;
    }

private:
    std::atomic<int> done_{0}, total_{0};
    mutable std::mutex mutex_;
    std::string label_;
    // Last: see the top of the file.
    std::future<std::string> result_;
};

}  // namespace background
