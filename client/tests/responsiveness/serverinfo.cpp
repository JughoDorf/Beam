#ifdef NDEBUG
#undef NDEBUG
#endif
#include "backend/beamserverinfo.h"
#include "backend/nvcomputer.h"
#include "settings/compatfetcher.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <algorithm>
#include <cassert>
#include <cstdio>

// No installed credentials, settings or network endpoints are accessed.
IdentityManager::IdentityManager() {}
IdentityManager* IdentityManager::get() { static IdentityManager identity; return &identity; }
QString IdentityManager::getUniqueId() { return "isolated-test"; }
QSslConfiguration IdentityManager::getSslConfig() { return QSslConfiguration::defaultConfiguration(); }
bool CompatFetcher::isGfeVersionSupported(QString) { return true; }
extern "C" const char* LiGetLaunchUrlQueryParameters() { return ""; }

static const QStringList fields = {
    "hostname", "uniqueid", "mac", "ServerCodecModeSupport", "MaxLumaPixelsHEVC", "LocalIP",
    "HttpsPort", "ExternalPort", "ExternalIP", "state", "PairStatus", "currentgame", "appversion",
    "GfeVersion", "gputype", "BeamServer", "BeamVersion", "BeamUser", "BeamControl", "BeamIndependentDisplays",
    "BeamPreviewSupported", "BeamActiveSessions", "BeamGamepad", "BeamDrawingSupported", "BeamDrawing", "BeamDrawingProtocol"
};
static QString fixture(int modes=40) {
    QString xml = "<root status_code=\"200\"><hostname>Игровой &amp; рабочий ПК</hostname><uniqueid>fixture-uuid</uniqueid>"
        "<mac>02:01:02:03:04:05</mac><ServerCodecModeSupport>3</ServerCodecModeSupport>"
        "<MaxLumaPixelsHEVC>1869449984</MaxLumaPixelsHEVC><LocalIP>192.0.2.10</LocalIP>"
        "<HttpsPort>49002</HttpsPort><ExternalPort>49000</ExternalPort><ExternalIP>198.51.100.2</ExternalIP>"
        "<state>SUNSHINE_SERVER_BUSY</state><PairStatus>1</PairStatus><currentgame>42</currentgame>"
        "<appversion>7.1.431.0</appversion><GfeVersion>3.23.0.74</GfeVersion><gputype>Test GPU</gputype>"
        "<SupportedDisplayMode>";
    for (int i=0;i<modes;++i) xml += QString("<DisplayMode><Width>%1</Width><Height>1080</Height><RefreshRate>120</RefreshRate></DisplayMode>").arg(1920+i);
    return xml + "</SupportedDisplayMode><BeamServer>1</BeamServer><BeamVersion>2.5.0</BeamVersion><BeamUser>viewer</BeamUser>"
        "<BeamControl>0</BeamControl><BeamIndependentDisplays>1</BeamIndependentDisplays>"
        "<BeamPreviewSupported>1</BeamPreviewSupported><BeamActiveSessions>2</BeamActiveSessions>"
        "<BeamGamepad>0</BeamGamepad><BeamDrawingSupported>1</BeamDrawingSupported><BeamDrawing>1</BeamDrawing><BeamDrawingProtocol>2</BeamDrawingProtocol></root>";
}
static qint64 run(const QString& xml, bool optimized, int iterations, quint64& checksum) {
    QElapsedTimer timer; timer.start();
    for (int n=0;n<iterations;++n) {
        if (optimized) {
            const BeamServerInfo info(xml);
            for (const auto& name : fields) checksum += info.value(name).size();
        } else {
            for (const auto& name : fields) checksum += NvHTTP::getXmlString(xml,name).size();
        }
    }
    return timer.nsecsElapsed();
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    const auto xml=fixture();
    const QStringList samples = {xml, "<root/>", "<root><hostname/><hostname>second</hostname></root>",
        "<root><unknown><hostname>nested</hostname></unknown><hostname>later</hostname></root>",
        "<root><BeamUser><![CDATA[user & <name>]]></BeamUser></root>",
        "<root><hostname>valid</hostname><BeamUser>broken", "<root><hostname>a<inner>b</inner>c</hostname></root>",
        "<root><hostname>bad & entity</hostname></root>"};
    for (const auto& sample:samples) {
        const BeamServerInfo info(sample);
        for (const auto& name:fields) assert(info.value(name)==NvHTTP::getXmlString(sample,name));
    }
    NvHTTP http(NvAddress("192.0.2.10",49000),0,QSslCertificate(),true);
    NvComputer host(http,xml);
    assert(host.name=="Игровой & рабочий ПК" && host.uuid=="fixture-uuid" && host.macAddress.toHex()=="020102030405");
    assert(host.beamUser=="viewer" && !host.beamControl && host.beamActiveSessions==2 && host.beamPreviewSupported);
    assert(host.beamIndependentDisplays && host.pairState==NvComputer::PS_PAIRED && host.currentGameId==42);
    assert(!host.beamGamepad && host.beamDrawing);
    assert(host.beamVersion == "2.5.0");
    auto legacy = xml;
    legacy.replace("<BeamDrawingProtocol>2</BeamDrawingProtocol>", "<BeamDrawingSeconds>5</BeamDrawingSeconds>");
    NvComputer legacyHost(http, legacy);
    assert(!legacyHost.beamDrawing);
    auto denied = xml;
    denied.replace("<BeamDrawing>1</BeamDrawing>", "<BeamDrawing>0</BeamDrawing>");
    NvComputer deniedHost(http, denied);
    assert(!deniedHost.beamDrawing);
    assert(host.displayModes.size()==40 && host.displayModes.first().width==1920 && host.displayModes.last().width==1959);
    NvComputer defaults(http,"<root><LocalIP>127.0.0.1</LocalIP><state>SUNSHINE_SERVER_FREE</state><currentgame>99</currentgame></root>");
    assert(defaults.name=="UNKNOWN" && defaults.localAddress.isNull() && defaults.activeHttpsPort==DEFAULT_HTTPS_PORT);
    assert(host.remoteAddress.port()==49000 && defaults.currentGameId==0 && defaults.beamControl && defaults.beamActiveSessions==-1);
    assert(defaults.serverCodecModeSupport==SCM_H264 && defaults.maxLumaPixelsHEVC==0);
    assert(!defaults.beamDrawing);
    std::printf("PASS scalar compatibility: %lld fixtures; real NvComputer fields/defaults/display modes\n",(long long)samples.size());
    for (const int modes : {0,40}) {
        const auto data=fixture(modes);
        quint64 beforeSum=0,afterSum=0; QList<qint64> before,after;
        for (int i=0;i<6;++i) {
            if(i%2) {after.append(run(data,true,1000,afterSum));before.append(run(data,false,1000,beforeSum));}
            else {before.append(run(data,false,1000,beforeSum));after.append(run(data,true,1000,afterSum));}
        }
        assert(beforeSum==afterSum && beforeSum>0);
        std::sort(before.begin(),before.end());std::sort(after.begin(),after.end());
        std::printf("BENCH scalar parse (%d modes), 1000 replies, median of 6 alternating runs: before=%.3f ms after=%.3f ms speedup=%.2fx\n",modes,before[3]/1e6,after[3]/1e6,double(before[3])/after[3]);
    }
}
