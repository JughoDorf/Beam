#include "nvapp.h"

#define SER_APPNAME "name"
#define SER_APPID "id"
#define SER_APPHDR "hdr"
#define SER_APPCOLLECTOR "appcollector"
#define SER_HIDDEN "hidden"
#define SER_DIRECTLAUNCH "directlaunch"
#define SER_BEAMNUMBER "beamnumber"
#define SER_BEAMALL "beamall"
#define SER_BEAMMODEL "beammodel"
#define SER_BEAMWIDTH "beamwidth"
#define SER_BEAMHEIGHT "beamheight"
#define SER_BEAMREFRESH "beamrefresh"
#define SER_BEAMPRIMARY "beamprimary"
#define SER_BEAMX "beamx"
#define SER_BEAMY "beamy"
#define SER_BEAMVIRTUAL "beamvirtual"

NvApp::NvApp(QSettings& settings)
{
    name = settings.value(SER_APPNAME).toString();
    id = settings.value(SER_APPID).toInt();
    hdrSupported = settings.value(SER_APPHDR).toBool();
    isAppCollectorGame = settings.value(SER_APPCOLLECTOR).toBool();
    hidden = settings.value(SER_HIDDEN).toBool();
    directLaunch = settings.value(SER_DIRECTLAUNCH).toBool();
    beamNumber = settings.value(SER_BEAMNUMBER).toInt();
    beamAll = settings.value(SER_BEAMALL).toBool();
    beamModel = settings.value(SER_BEAMMODEL).toString();
    beamWidth = settings.value(SER_BEAMWIDTH).toInt();
    beamHeight = settings.value(SER_BEAMHEIGHT).toInt();
    beamRefresh = settings.value(SER_BEAMREFRESH).toInt();
    beamPrimary = settings.value(SER_BEAMPRIMARY).toBool();
    beamX = settings.value(SER_BEAMX).toInt();
    beamY = settings.value(SER_BEAMY).toInt();
    beamVirtual = settings.value(SER_BEAMVIRTUAL).toBool();
}

void NvApp::serialize(QSettings& settings) const
{
    settings.setValue(SER_APPNAME, name);
    settings.setValue(SER_APPID, id);
    settings.setValue(SER_APPHDR, hdrSupported);
    settings.setValue(SER_APPCOLLECTOR, isAppCollectorGame);
    settings.setValue(SER_HIDDEN, hidden);
    settings.setValue(SER_DIRECTLAUNCH, directLaunch);
    settings.setValue(SER_BEAMNUMBER, beamNumber);
    settings.setValue(SER_BEAMALL, beamAll);
    settings.setValue(SER_BEAMMODEL, beamModel);
    settings.setValue(SER_BEAMWIDTH, beamWidth);
    settings.setValue(SER_BEAMHEIGHT, beamHeight);
    settings.setValue(SER_BEAMREFRESH, beamRefresh);
    settings.setValue(SER_BEAMPRIMARY, beamPrimary);
    settings.setValue(SER_BEAMX, beamX);
    settings.setValue(SER_BEAMY, beamY);
    settings.setValue(SER_BEAMVIRTUAL, beamVirtual);
}
