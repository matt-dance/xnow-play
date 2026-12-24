// SPDX-License-Identifier: GPL-3.0-or-later
#include "../xbox/covers.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::exit(1);}}while(0)
namespace {
template<class F> void waitFor(F f){
    for(int i=0;i<3000;++i){if(f())return;std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    CHECK(false);
}
}
int main(){
    std::atomic_uint starts=0,finished=0,errors=0;
    std::atomic_bool release=false;
    Covers queue([&](Cover& cover,opennow::Http&){
        ++starts;
        if(cover.url=="a"||cover.url=="b")while(!release)std::this_thread::yield();
        if(cover.url=="bad"){++errors;throw std::runtime_error("failed decode");}
        cover.pixels.resize(256);++finished;
        return Covers::Result::ready;
    });
    // Navigate while both decoders are busy. A cancelled image may still finish.
    queue.want({"a","b"});waitFor([&]{return starts==2;});
    queue.want({"bad","current"});release=true;
    Cover c;waitFor([&]{return queue.take(c);});CHECK(c.url=="current");
    waitFor([&]{return errors==1&&finished==3;});
    std::vector<std::string> page;
    for(int i=0;i<32;++i)page.push_back(std::to_string(i));
    queue.want(page);
    waitFor([&]{return finished>=3+Covers::capacity;});
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(finished==3+Covers::capacity);
    // A full queue must release expired artwork even without an intervening take.
    for(unsigned i=0;i<1000;++i)queue.want({"hero"+std::to_string(i),"cover"+std::to_string(i)});
    queue.want({});CHECK(!queue.take(c));
    queue.want({"last"});waitFor([&]{return queue.take(c);});CHECK(c.url=="last");
    queue.want(page); // shut down with requests outstanding
}
