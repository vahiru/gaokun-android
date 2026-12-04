// SPDX-License-Identifier: Apache-2.0
// Standalone Linux host test. Redirect only this translation unit's syscalls.
#include "Core.h"
#include "gaokun3_fpcmd.h"
#include <cassert>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/gpio.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <ctime>
#include <vector>
#include <algorithm>
static bool owned, loaded, high, failInit, failUnload, failReadback, failCapture;
static bool acceptBase = true;
static int64_t nowMs = 1000000;
static bool sensorGoodix;
static unsigned decodeCalls, goodixDecodeCalls, captures, statusFinger;
static std::vector<bool> goodixWithBase;
static unsigned strapBits, strapHeld;
static std::vector<std::string> events;
// GPIO181（fd 104）与手指报告：irqLine为false时申请失败，fdt为false时内核没有报告（ENOTTY）。
// reports依次是每次等待中MCU送来的包（0为其他包）；用完后poll()等到超时，时钟随之前进。
static bool irqLine, irqHeld, irqHigh, fdt = true;
static std::vector<int> reports;
static std::vector<uint32_t> arms;
static unsigned irqEdges, reads, disarms;
// 前几次ARM_FDT依次以这些errno失败。early时布防期间已收到报告（ARM_FDT返回1，线不升高）。
// phantomEdges：来上升沿时线已回落（系统恢复后内核重新布防时读走了应答）。stuckHigh：读过之后
// 线仍为高。READ_FDT只能在线为高、布防返回1或刚等到上升沿之后调用。
static std::vector<int> armErrors;
static bool early, earlyArmed, pollEdge, stuckHigh;
static unsigned phantomEdges;
static int mockOpen(const char* path, int) {
    if (!strcmp(path,"/dev/gpiochip4")) return 101;
    assert(!strcmp(path,"/dev/gaokun3_fpcmd")); return 100;
}
static int mockClose(int fd) {
    if (fd == 102) { assert(!loaded); owned=false; events.push_back("release"); }
    if (fd == 104) { assert(irqHeld); irqHeld=false; events.push_back("irq-release"); }
    if (fd == 103) { assert(strapHeld); strapHeld=0; }
    return 0;
}
static int mockIoctl(int fd, unsigned long command, void* arg=nullptr) {
    if (fd == 100) {
        if (command == GAOKUN3_FPCMD_IOC_CAPTURE) {
            auto* request=static_cast<gaokun3_fpcmd_capture*>(arg);
            const auto& p=sensorGoodix ? gaokun3::kGoodix : gaokun3::kFocalTech;
            assert(loaded && request->image_bytes==p.captureBytes && !request->reserved);
            if (failCapture) {errno=EIO;return -1;}
            memset(reinterpret_cast<void*>(request->user_ptr),0x42,request->image_bytes);
            ++captures; events.push_back("capture");
            return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_SET_SENSOR) {
            assert(loaded && owned && !high);
            assert(*static_cast<uint32_t*>(arg)==GAOKUN3_FPCMD_SENSOR_GOODIX);
            sensorGoodix=true; events.push_back("goodix"); return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_GET_FINGER_STATUS) {
            *static_cast<uint8_t*>(arg)=statusFinger; return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_ARM_FDT) {
            assert(loaded && sensorGoodix);
            if (!fdt) { errno=ENOTTY; return -1; }
            const uint32_t mode=*static_cast<uint32_t*>(arg);
            if (mode == GAOKUN3_FPCMD_FDT_NONE) { ++disarms; return 0; }
            if (!armErrors.empty()) { errno=armErrors.front(); armErrors.erase(armErrors.begin()); return -1; }
            arms.push_back(mode);
            // The ack of FDT down raised the line; the driver read it during the ioctl.
            if (mode == GAOKUN3_FPCMD_FDT_DOWN) ++irqEdges;
            if (early) { early=false; earlyArmed=true; return 1; }
            return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_READ_FDT) {
            assert(loaded && (irqHigh || earlyArmed || pollEdge));
            earlyArmed=pollEdge=false;
            uint8_t report=GAOKUN3_FPCMD_FDT_NONE;
            if (!reports.empty()) { report=uint8_t(reports.front()); reports.erase(reports.begin()); }
            *static_cast<uint8_t*>(arg)=report;
            if (!stuckHigh) irqHigh=false;
            ++reads; return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_LOAD) {
            loaded=true; events.push_back("load"); return 0;
        }
        if (command == GAOKUN3_FPCMD_IOC_UNLOAD) {
            events.push_back("unload");
            if (failUnload) { errno=EIO; return -1; }
            loaded=false; return 0;
        }
        assert(command == GAOKUN3_FPCMD_IOC_INIT);
        assert(owned && !high && loaded); events.push_back("init");
        if (failInit) { errno=EPROTO; return -1; }
        return 0;
    }
    if (command == GPIO_GET_CHIPINFO_IOCTL) {
        auto* ci=static_cast<gpiochip_info*>(arg);
        strcpy(ci->label,"f100000.pinctrl"); ci->lines=230; return 0;
    }
    if (command == GPIO_V2_GET_LINE_IOCTL &&
        static_cast<gpio_v2_line_request*>(arg)->offsets[0]==61) {
        // Straps: both lines, input only, no bias or output attributes.
        auto* r=static_cast<gpio_v2_line_request*>(arg);
        assert(r->num_lines==2 && r->offsets[1]==62 && !strapHeld);
        assert(r->config.flags==GPIO_V2_LINE_FLAG_INPUT && !r->config.num_attrs);
        r->fd=103; strapHeld=1; return 0;
    }
    if (fd == 103 && command == GPIO_V2_LINE_GET_VALUES_IOCTL) {
        auto* v=static_cast<gpio_v2_line_values*>(arg);
        assert(v->mask==3 && strapHeld); v->bits=strapBits; return 0;
    }
    if (command == GPIO_V2_GET_LINE_IOCTL &&
        static_cast<gpio_v2_line_request*>(arg)->offsets[0]==181) {
        // MCU interrupt: input, rising edges, no bias or output attributes.
        auto* r=static_cast<gpio_v2_line_request*>(arg);
        assert(r->num_lines==1 && owned && loaded && !irqHeld);
        assert(r->config.flags==(GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_EDGE_RISING));
        assert(!r->config.num_attrs);
        if (!irqLine) { errno=EBUSY; return -1; }
        r->fd=104; irqHeld=true; events.push_back("irq"); return 0;
    }
    if (fd == 104 && command == GPIO_V2_LINE_GET_VALUES_IOCTL) {
        assert(irqHeld);
        static_cast<gpio_v2_line_values*>(arg)->bits=irqHigh; return 0;
    }
    if (command == GPIO_V2_GET_LINE_IOCTL) {
        auto* r=static_cast<gpio_v2_line_request*>(arg);
        assert(r->offsets[0]==185 && r->num_lines==1 && !owned);
        assert(r->config.flags==(GPIO_V2_LINE_FLAG_OUTPUT|GPIO_V2_LINE_FLAG_BIAS_PULL_UP));
        assert(r->config.attrs[0].attr.values==1);
        r->fd=102; owned=true; high=true; events.push_back("acquire-high"); return 0;
    }
    assert(fd==102 && owned);
    if (command == GPIO_V2_LINE_GET_VALUES_IOCTL) {
        if (failReadback) { errno=EIO; return -1; }
        static_cast<gpio_v2_line_values*>(arg)->bits=high; return 0;
    }
    if (command == GPIO_V2_LINE_SET_VALUES_IOCTL) {
        assert(high && !static_cast<gpio_v2_line_values*>(arg)->bits);
        high=false; events.push_back("low"); return 0;
    }
    assert(command == GPIO_V2_LINE_SET_CONFIG_IOCTL && !loaded);
    assert(static_cast<gpio_v2_line_config*>(arg)->flags==
           (GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN));
    events.push_back("restore"); return 0;
}
static int mockClockGettime(clockid_t, timespec* t) {
    t->tv_sec = nowMs / 1000; t->tv_nsec = nowMs % 1000 * 1000000; return 0;
}
// 一次poll()：有未读的上升沿立即返回；还有排好的包时，MCU此刻送来（拉高并记一个上升沿）；
// 都没有就等到超时。fds[1]是唤醒用的eventfd（fd 105），wakeNow时可读。
static bool wakeNow;
static int mockPoll(pollfd* fds, nfds_t n, int timeout) {
    assert(fds[0].fd==104 && irqHeld);
    for (nfds_t i=0;i<n;++i) fds[i].revents=0;
    if (n == 2 && wakeNow) { assert(fds[1].fd==105); fds[1].revents=POLLIN; return 1; }
    if (!irqEdges && timeout && phantomEdges) { --phantomEdges; ++irqEdges; }
    else if (!irqEdges && timeout && !reports.empty()) { irqHigh=true; ++irqEdges; }
    if (irqEdges) { fds[0].revents=POLLIN; if (timeout) pollEdge=true; return 1; }
    nowMs += timeout; return 0;
}
static ssize_t mockRead(int fd, void*, size_t size) {
    assert(fd==104 && irqEdges && size>=sizeof(gpio_v2_line_event));
    irqEdges=0; return sizeof(gpio_v2_line_event);
}
#define open mockOpen
#define close mockClose
#define ioctl mockIoctl
#define clock_gettime mockClockGettime
#define poll mockPoll
#define read mockRead
#include "Transport.cpp"
#undef read
#undef poll
#undef clock_gettime
#undef ioctl
#undef close
#undef open
namespace gaokun3 {
bool decode(const uint8_t*, Gaokun3Frame*) { ++decodeCalls;return false; }
bool decodeGoodix(const uint16_t* raw, const uint16_t* base, Gaokun3Frame*) {
    assert(raw[0]==0x4242); ++goodixDecodeCalls; goodixWithBase.push_back(base); return base;
}
bool goodixBaseUsable(const uint16_t* candidate, const uint16_t* current) {
    return candidate[0]==0x4242 && (!current || acceptBase);
}
const SensorProfile* profileFromStraps(bool g61, bool g62) {
    return g61 && !g62 ? &kGoodix : !g61 && g62 ? &kFocalTech : nullptr;
}
}
static void reset() {
    owned=loaded=high=failInit=failUnload=failReadback=failCapture=sensorGoodix=false;
    irqLine=irqHeld=irqHigh=false;fdt=true;reports.clear();arms.clear();irqEdges=reads=disarms=0;
    armErrors.clear(); early=earlyArmed=pollEdge=stuckHigh=wakeNow=false; phantomEdges=0;
    acceptBase=true;
    decodeCalls=goodixDecodeCalls=captures=statusFinger=0;events.clear();goodixWithBase.clear();
}
int main() {
    // GPIO61 is bit 0, GPIO62 bit 1; the lines are released after reading.
    for (auto [bits,want] : {std::pair{2u,&gaokun3::kFocalTech},{1u,&gaokun3::kGoodix},
                             {0u,nullptr},{3u,nullptr}}) {
        strapBits=bits; assert(gaokun3::Transport::detect()==want); assert(!strapHeld);
    }
    reset();
    { gaokun3::Transport t(gaokun3::kFocalTech); assert(t.start()); assert(owned && loaded);
      assert(t.stop()); assert(!owned && !loaded); }
    assert((events==std::vector<std::string>{"load","acquire-high","low","init","unload","restore","release"}));
    reset();
    { gaokun3::Transport t(gaokun3::kFocalTech);
      std::array<uint8_t,gaokun3::kFocalTech.captureBytes> raw{};
      assert(!t.captureRaw(raw.data(),raw.size()) && errno==ENODEV);
      assert(t.start());assert(t.captureRaw(raw.data(),raw.size()));
      assert(raw.front()==0x42 && raw.back()==0x42 && decodeCalls==0);
      assert(!t.captureRaw(raw.data(),raw.size()-2) && errno==EINVAL);
      Gaokun3Frame frame{};bool usable=true;
      uint8_t finger=1; assert(t.status(&finger) && !finger && captures==1); // no base capture
      assert(t.capture(&frame,&usable) && !usable && decodeCalls==1);
      failCapture=true;assert(!t.captureRaw(raw.data(),raw.size()) && errno==EIO);
      assert(decodeCalls==1 && !goodixDecodeCalls);assert(t.stop()); }
    assert(std::find(events.begin(),events.end(),"goodix")==events.end());
    reset();
    // Goodix: SET_SENSOR before INIT; the no-finger frame is taken while the
    // status reads 0 and used for the next capture.
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start());
      assert((events==std::vector<std::string>{"load","acquire-high","low","goodix","init"}));
      Gaokun3Frame frame{};bool usable=false;
      statusFinger=1; assert(t.capture(&frame,&usable) && !usable);   // finger since start
      uint8_t finger=0; assert(t.status(&finger) && finger && captures==1);
      // The first base waits until the key has been clear for 2 s.
      statusFinger=0; assert(t.status(&finger) && !finger && captures==1);
      nowMs += 1999; assert(t.status(&finger) && captures==1);
      nowMs += 1; assert(t.status(&finger) && !finger && captures==2);
      assert(t.status(&finger) && captures==2);                        // fresh base kept
      assert(t.capture(&frame,&usable) && usable && captures==3);
      assert((goodixWithBase==std::vector<bool>{false,true}));
      // The first frame of a session is retaken soon; later ones last 60 s.
      nowMs += 5000; assert(t.status(&finger) && captures==4);
      nowMs += 5000; assert(t.status(&finger) && captures==4);
      // A lift-off does not retake it (the finger's trace would be in it).
      statusFinger=1; assert(t.status(&finger) && finger && captures==4);
      statusFinger=0; assert(t.status(&finger) && !finger && captures==4);
      nowMs += 55000; assert(t.status(&finger) && captures==5);
      // A refresh that falls due during a press waits 2 s after the lift.
      statusFinger=1; nowMs += 60000; assert(t.status(&finger) && finger && captures==5);
      statusFinger=0; assert(t.status(&finger) && !finger && captures==5);
      nowMs += 1000; assert(t.status(&finger) && captures==5);
      nowMs += 1000; assert(t.status(&finger) && captures==6);
      // Rejected candidates are retried every 5 s; the third, 10 s after the
      // first, replaces the base anyway.
      acceptBase=false;
      nowMs += 60000; assert(t.status(&finger) && captures==7);
      nowMs += 4000; assert(t.status(&finger) && captures==7);
      nowMs += 1000; assert(t.status(&finger) && captures==8);
      nowMs += 5000; assert(t.status(&finger) && captures==9);
      nowMs += 5000; assert(t.status(&finger) && captures==9);   // accepted
      assert(t.stop()); }
    // A new session starts without a base; with the key clear at the first
    // poll it is taken at once.
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start());
      Gaokun3Frame frame{};bool usable=true;
      assert(t.capture(&frame,&usable) && !usable);
      const unsigned before = captures;
      statusFinger=0; uint8_t finger=1; assert(t.status(&finger) && !finger && captures==before+1);
      assert(t.stop()); }
    // Pressing again while it waits starts the 2 s over.
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start());
      const unsigned before = captures; uint8_t finger=0;
      statusFinger=1; assert(t.status(&finger) && finger);
      statusFinger=0; nowMs += 1500; assert(t.status(&finger) && captures==before);
      statusFinger=1; assert(t.status(&finger) && finger);
      statusFinger=0; nowMs += 1500; assert(t.status(&finger) && captures==before);
      nowMs += 500; assert(t.status(&finger) && captures==before+1);
      assert(t.stop()); }
    reset(); failInit=true;
    { gaokun3::Transport t(gaokun3::kFocalTech); assert(!t.start()); assert(!owned && !loaded); }
    reset(); failReadback=true;
    { gaokun3::Transport t(gaokun3::kFocalTech); assert(!t.start()); assert(!owned && !loaded); }
    reset();
    { gaokun3::Transport t(gaokun3::kFocalTech); assert(t.start()); failUnload=true;
      assert(!t.stop()); assert(owned && loaded);
      const auto count=events.size(); assert(!t.start()); assert(events.size()==count); }
    assert(owned && loaded); // Failed shutdown never restores/releases reset.
    // Goodix finger reports: the interrupt line is taken after INIT and given back
    // before the TA shutdown; FocalTech never takes it.
    reset(); irqLine=true;
    { gaokun3::Transport t(gaokun3::kFocalTech); assert(t.start() && !t.fingerReports());
      bool got=true; assert(!t.waitFinger(false,1000,-1,&got) && errno==EOPNOTSUPP); assert(t.stop()); }
    assert(std::find(events.begin(),events.end(),"irq")==events.end());
    reset(); irqLine=true;
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start() && t.fingerReports());
      assert((events==std::vector<std::string>{"load","acquire-high","low","goodix","init","irq"}));
      // A report ends the wait without any status read or capture.
      bool got=false;
      reports={GAOKUN3_FPCMD_FDT_DOWN}; const int64_t before=nowMs;
      assert(t.waitFinger(false,60000,-1,&got) && got && reads==1 && nowMs==before && captures==0);
      reports={GAOKUN3_FPCMD_FDT_UP};
      assert(t.waitFinger(true,60000,-1,&got) && got && reads==2);
      assert((arms==std::vector<uint32_t>{GAOKUN3_FPCMD_FDT_DOWN,GAOKUN3_FPCMD_FDT_UP}));
      // The finger stayed until the lift-off report: the base waits 2 s from it.
      assert(t.baseDueInMs()==2000);
      // Without a report it waits until the timeout; with none left, it does not arm.
      arms.clear(); assert(t.waitFinger(false,5000,-1,&got) && !got && nowMs==before+5000 && arms.size()==1);
      arms.clear(); assert(t.waitFinger(false,0,-1,&got) && !got && arms.empty());
      // Another packet or the other report arms again, as often as it comes.
      arms.clear(); reports={0,GAOKUN3_FPCMD_FDT_UP,GAOKUN3_FPCMD_FDT_DOWN};
      assert(t.waitFinger(false,60000,-1,&got) && got && arms.size()==3 && reports.empty());
      // Edges whose packet the kernel already read (the ack of its arming after
      // resume): read anyway, never counted against the line.
      arms.clear(); phantomEdges=3; const unsigned before3=reads;
      assert(t.waitFinger(false,60000,-1,&got) && !got && reads==before3+3 && arms.size()==4);
      // Too many packets without a report in one wait: back to the caller, which
      // checks the status after 300 ms; the reports stay in use.
      arms.clear(); reports={0,0,0,0,0};
      assert(!t.waitFinger(false,60000,-1,&got) && !got && errno==EAGAIN && arms.size()==5);
      assert(t.fingerReports() && reports.empty());
      // A report read while arming: no edge comes for it, it is read at once.
      early=true; reports={GAOKUN3_FPCMD_FDT_DOWN}; const int64_t at=nowMs;
      assert(t.waitFinger(false,60000,-1,&got) && got && reports.empty() && nowMs==at);
      // Woken (cancel or close): it ends the arming in the driver.
      wakeNow=true; assert(t.waitFinger(false,60000,105,&got) && !got && disarms==1);
      wakeNow=false; t.disarm(); assert(disarms==1);                // nothing armed any more
      // An MCU error counts once; the third in a row ends the reports.
      armErrors={EPROTO}; assert(!t.waitFinger(false,1000,-1,&got) && errno==EPROTO && t.fingerReports());
      assert(t.waitFinger(false,1000,-1,&got) && !got);              // an arming resets the count
      armErrors={EPROTO,EPROTO};
      assert(!t.waitFinger(false,1000,-1,&got) && !t.waitFinger(false,1000,-1,&got) && t.fingerReports());
      armErrors={EPROTO}; assert(!t.waitFinger(false,1000,-1,&got) && errno==EOPNOTSUPP);
      assert(!t.fingerReports() && !irqHeld);
      assert(t.stop()); }
    assert((events==std::vector<std::string>{"load","acquire-high","low","goodix","init","irq",
                                             "irq-release","unload","restore","release"}));
    // The line stays high with no report to read: the reports are dropped, and
    // the driver is told to stop arming.
    reset(); irqLine=true;
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start()); bool got=true;
      irqHigh=stuckHigh=true;
      assert(!t.waitFinger(false,60000,-1,&got) && !got && errno==EOPNOTSUPP && arms.size()==4);
      assert(reads==4 && disarms==1 && !t.fingerReports());
      assert(t.stop()); }
    // A kernel without reports, or a line held elsewhere: the status is polled.
    reset(); irqLine=true; fdt=false;
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start() && t.fingerReports());
      bool got=true;
      assert(!t.waitFinger(false,1000,-1,&got) && !got && errno==EOPNOTSUPP && !t.fingerReports() && !irqHeld);
      assert(t.stop()); }
    reset();
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start() && !t.fingerReports() && !irqHeld);
      assert(t.stop()); }
    // The next no-finger frame is due 2 s after the last finger, or with the
    // refresh interval; without a base at once.
    reset();
    { gaokun3::Transport t(gaokun3::kGoodix); assert(t.start());
      assert(t.baseDueInMs()==0);
      uint8_t finger=1; statusFinger=0; assert(t.status(&finger) && !finger && captures==1);
      assert(t.baseDueInMs()==5000);              // the first base is retaken soon
      statusFinger=1; assert(t.status(&finger) && finger);
      assert(t.baseDueInMs()==5000); nowMs+=4000; assert(t.baseDueInMs()==1000);
      assert(t.status(&finger) && finger); assert(t.baseDueInMs()==2000);   // 2 s after the finger
      assert(t.stop()); }
    std::cout << "PASS: encoded capture/decode boundary, Goodix selection and no-finger frame, held pull-up reset, readback, init failure cleanup, shutdown failure retention, finger reports\n";
}
