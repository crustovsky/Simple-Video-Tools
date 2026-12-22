// background::Job: outcome, cancel, progress, and leaving by an
// exception while the worker still runs.

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "job.h"

using background::Job;

namespace {

void wait_until_finished(const Job &job) {
    for (int i = 0; i < 2000 && job.running(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}  // namespace

TEST_CASE("a job reports progress and ends with nothing to say") {
    Job job;
    CHECK(!job.pending());
    CHECK(!job.running());
    CHECK(!job.finished());
    job.start(
        [](const Job::Report &report, const std::atomic<bool> *) {
            report(3, 10, "third");
        },
        "cancelled");
    CHECK(job.pending());
    wait_until_finished(job);
    REQUIRE(job.finished());
    CHECK(job.done() == 3);
    CHECK(job.total() == 10);
    CHECK(job.label() == "third");
    CHECK(job.take() == "");
    CHECK(!job.pending());
    CHECK(!job.finished());

    // Started again, it begins from nothing.
    job.start([](const Job::Report &, const std::atomic<bool> *) {}, "");
    wait_until_finished(job);
    CHECK(job.done() == 0);
    CHECK(job.label() == "");
    CHECK(job.take() == "");
}

TEST_CASE("a failing job says why; a cancelled one says it was cancelled") {
    Job job;
    job.start(
        [](const Job::Report &, const std::atomic<bool> *) {
            throw std::runtime_error("disk full");
        },
        "cancelled");
    CHECK(job.take() == "disk full");

    job.start(
        [](const Job::Report &, const std::atomic<bool> *cancel) {
            while (!cancel->load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            // However the work words its giving up.
            throw std::runtime_error("interrupted by signal");
        },
        "cancelled");
    CHECK(job.running());
    job.cancel = true;
    CHECK(job.take() == "cancelled");

    // A thrown value that is no exception still ends in words.
    job.start([](const Job::Report &, const std::atomic<bool> *) { throw 7; },
              "cancelled");
    CHECK(job.take() == "Unknown failure.");
}

TEST_CASE("leaving while a job runs stops it and waits for it") {
    std::atomic<bool> ended{false};
    {
        Job job;
        job.start(
            [&ended](const Job::Report &, const std::atomic<bool> *cancel) {
                while (!cancel->load())
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(1));
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                ended = true;
            },
            "cancelled");
        CHECK(job.running());
    }
    // The destructor asked it to stop and did not return before it had.
    CHECK(ended);
}
