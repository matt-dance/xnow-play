// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "http.hpp"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Only the visible covers are requested. CPU pixels cross threads, Direct2D objects never do.
struct Cover {
    std::string url;
    unsigned width=0,height=0;
    std::vector<std::uint8_t> pixels;
};
class Covers {
public:
    Covers();
    ~Covers();
    void request(std::deque<std::string> urls);
    bool take(Cover&);
private:
    void run();
    opennow::Http http_;
    std::mutex lock_;
    std::condition_variable wake_;
    std::deque<std::string> pending_;
    std::deque<Cover> ready_;
    bool quit_=false;
    std::thread thread_;
};
