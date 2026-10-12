#include "backend/beampollwake.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QThread>
#include <thread>
#include <cstdio>
#include <cstdlib>

static void require(bool ok,const char* text) {
    if (!ok) { std::fprintf(stderr,"FAIL: %s\n",text); std::exit(1); }
}
int main(int argc,char**argv) {
    QCoreApplication app(argc,argv);
    BeamPollWake wake;
    wake.refresh();wake.refresh();
    QElapsedTimer elapsed;elapsed.start();
    require(wake.wait(3000)&&elapsed.elapsed()<500,"refresh before sleep is not lost");
    require(wake.takeRefresh()&&!wake.takeRefresh(),"refreshes coalesce");
    elapsed.restart();require(wake.wait(40)&&elapsed.elapsed()>=30,"ordinary idle wait preserves polling interval");
    for (int i=0;i<100;++i) {
        BeamPollWake concurrent;QSemaphore ready,done;
        std::thread worker([&]{ready.release();require(concurrent.wait(3000),"refresh keeps worker alive");require(concurrent.takeRefresh(),"worker consumes refresh");done.release();});
        ready.acquire();if(i%2)QThread::msleep(1);
        concurrent.refresh();require(done.tryAcquire(1,1000),"refresh wakes sleeping worker and handles race before wait");worker.join();
    }
    for (int i=0;i<100;++i) {
        BeamPollWake concurrent;QSemaphore ready,done;
        std::thread worker([&]{ready.release();require(!concurrent.wait(3000),"stop wins over refresh");done.release();});
        ready.acquire();if(i%2)QThread::msleep(1);
        concurrent.stop();concurrent.refresh();require(done.tryAcquire(1,1000),"stop wakes worker immediately");worker.join();
        require(!concurrent.wait(3000),"stop remains effective on subsequent waits");
    }
    puts("PASS poll wake: timeout, coalescing, pending refresh and 200 stop/refresh races");
}
