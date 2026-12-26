#include "vulkan/runtime_state.h"
#include <iostream>
#include <thread>

using namespace ef::vk;
#define CHECK(expr) do { if (!(expr)) {std::cerr<<"Failed line "<<__LINE__<<": "<<#expr<<"\n";return 1;} } while(0)

int main() {
    Metrics m;
    auto &window=m.samplesByTime;
    m.scriptCost.ns=900;
    m.finish_frame(1,0,100,'P',true,1,110);
    CHECK(!window.measured && !window.kept);
    // A periodic log can drain the aggregate inside the next interval.
    m.scriptCost.ns+=100;
    CHECK(m.scriptCost.per(1)==0.001);
    m.scriptCost.ns+=500;
    m.firstDraw=301;m.lastDraw=410;m.drawThread=3;
    m.currentPipelines.firstUse=250;
    m.note_submit(50);m.note_submit(70);m.note_present(400);
    m.finish_frame(2,100,20'000'100,'P',true,1,310);
    const auto &s=window.slow[0];
    CHECK(window.measured==1 && window.over20==1 && window.focusedOver20==1 && !window.over50);
    CHECK(s.frame==2 && s.cycles==200 && s.script==600 && s.firstUse==250);
    CHECK(s.drawThread==3 && s.firstDraw==201 && s.lastDraw==310);
    CHECK(s.driver.submit.calls==2 && s.driver.submit.peak==70 && s.driver.submit.total==120);
    CHECK(s.driver.present.total==400 && m.slowestPipelines.frame==2);
    m.finish_frame(3,100,50'000'100,'D',false,2,700);
    CHECK(window.kept==2 && window.over50==1 && !s.cycles && !s.drawThread && !s.driver.submit.calls);
    for (unsigned i=4;i<=14;++i) m.finish_frame(i,100,100+i*10'000'000,'P',true,1,i*100);
    CHECK(window.kept==6 && window.over20==13 && window.over50==11 && window.focusedOver20==12);
    CHECK(window.slow.front().frame==14 && window.slow.back().frame==9);
    CHECK(window.driver.submit.calls==2 && window.driver.present.total==400);
    m.note_present(500);
    m.reset_frames();
    CHECK(!window.kept && !m.queues.take().present.calls);
    // Concurrent submit and present completions must stay coherent.
    std::jthread a([&]{for (int i=0;i<1000;++i) m.note_submit(3);});
    std::jthread b([&]{for (int i=0;i<1000;++i) m.note_present(5);});
    for (int i=0;i<50;++i) m.finish_frame(i,1,2,'P',true,1,0);
    a.join();b.join();
    m.finish_frame(51,1,2,'P',true,1,0);
    CHECK(window.driver.submit.total==3000 && window.driver.present.total==5000);
    CHECK(window.driver.submit.peak==3 && window.driver.present.peak==5);
    return 0;
}
