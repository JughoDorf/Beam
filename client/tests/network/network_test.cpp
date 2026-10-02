#include "settings/streamingpreferences.h"
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

namespace WMUtils {
bool isRunningWayland() { return false; }
bool isGpuSlow() { return false; }
}
static void require(bool ok, const char* msg) {
    if (!ok) { std::fprintf(stderr,"FAIL: %s\n",msg); std::exit(1); }
}
int main(int argc,char**argv) {
    QGuiApplication app(argc,argv);
    QTemporaryDir dir;
    require(dir.isValid(),"isolated settings directory");
    QCoreApplication::setOrganizationName("BeamDefaultTest");
    QCoreApplication::setApplicationName("NetworkBaseline");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,dir.path());
    QSettings::setPath(QSettings::IniFormat,QSettings::SystemScope,dir.path());
    auto* prefs=StreamingPreferences::get();
    require(prefs->enableVsync&&!prefs->framePacing,"new settings use Moonlight V-sync/pacing defaults");
    require(prefs->metaObject()->indexOfProperty("beamNetworkMode")<0,"optimization profile no longer exposed");
    for (const QVariant& oldValue : {QVariant(0), QVariant(1), QVariant(2), QVariant("invalid")}) {
        QSettings().setValue("beamnetworkmode",oldValue);
        prefs->reload();
        require(prefs->packetSize==0,"legacy profile cannot override original packet policy");
        prefs->setBeamMode(StreamingPreferences::BM_FULL);
        require(prefs->packetSize==0,"Full mode keeps original packet policy");
        prefs->setBeamMode(StreamingPreferences::BM_WORK);
        require(prefs->packetSize==0,"Work mode keeps original packet policy");
        prefs->save();
        require(!QSettings().contains("beamnetworkmode"),"obsolete profile cleared on save");
    }
    QSettings().setValue("packetsize",1200);
    prefs->reload();
    require(prefs->packetSize==1200,"explicit standard Moonlight packet override retained");
    prefs->enableVsync=false;prefs->save();prefs->reload();
    require(!prefs->enableVsync,"explicit saved V-sync choice retained");
    std::puts("NETWORK BASELINE PASS: removed profile, legacy settings inert, both modes, explicit standard override retained");
}
