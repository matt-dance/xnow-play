// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "http.hpp"
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
// CPU pixels cross threads, Direct2D objects never do.
struct Cover {
    std::string url;
    unsigned width=0,height=0;
    std::vector<std::uint8_t> pixels;
};
// Downloads and decodes artwork, a few at a time, each on its own kept connection.
class Covers {
public:
    Covers();
    enum class Result { ready, retry, failed };
    using Fetch=std::function<Result(Cover&,opennow::Http&)>;
    explicit Covers(Fetch fetch);
    static constexpr unsigned capacity=4; // decoded images waiting for the UI
    ~Covers();
    // Replaces what to fetch, most important first. Downloads still wanted carry on. Empty stops
    // everything and lets artwork that failed be tried again later.
    void want(std::vector<std::string> urls);
    bool take(Cover&);
private:
    using Clock=std::chrono::steady_clock;
    struct Worker {opennow::Http http;std::string url;std::thread thread;};
    struct Attempt {unsigned count=0;Clock::time_point next{};bool failed=false;};
    void run(Worker&);
    void stop() noexcept;
    Fetch fetch_;
    std::mutex lock_; // guards everything below, except each worker's http
    std::condition_variable wake_;
    std::vector<std::string> wanted_;
    std::map<std::string,Attempt> attempts_;
    std::deque<Cover> ready_;
    bool quit_=false,warned_=false;
    std::array<Worker,2> workers_;
};
