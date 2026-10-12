#define SDL_MAIN_HANDLED
#include "backend/beamdiscovery.h"
#include "backend/beamwol.h"
#include "streaming/beamvideoscale.h"
#include "settings/streamingpreferences.h"
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QElapsedTimer>
#include <QThread>
#include <qmdnsengine/browser.h>
#include <qmdnsengine/abstractserver.h>
#include <qmdnsengine/service.h>
#include <qmdnsengine/record.h>
#include <qmdnsengine/message.h>
#include <qmdnsengine/dns.h>
#include <cstdio>
#include <cstdlib>

namespace WMUtils { bool isRunningWayland(){return false;} bool isGpuSlow(){return false;} }
void require(bool ok,const char* text){if(!ok){fprintf(stderr,"FAIL: %s\n",text);exit(1);}}
void spin(const std::function<bool()>& done, int ms=5000){
    QElapsedTimer t;t.start();while(!done()&&t.elapsed()<ms){QCoreApplication::processEvents();QThread::msleep(1);}require(done(),"async operation completes");
}
class FakeMdns : public QMdnsEngine::AbstractServer {
public:
    void sendMessage(const QMdnsEngine::Message&) override {}
    void sendMessageToAll(const QMdnsEngine::Message&) override {}
    void deliver(const QMdnsEngine::Message& m){emit messageReceived(m);}
};
int main(int argc,char**argv){
    QGuiApplication app(argc,argv);QTemporaryDir temp;require(temp.isValid(),"temporary settings");
    QCoreApplication::setOrganizationName("BeamTest");QCoreApplication::setApplicationName("Discovery205");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());QSettings::setPath(QSettings::IniFormat,QSettings::SystemScope,temp.path());
    auto*p=StreamingPreferences::get();require(p->beamOverlayButton&&!p->beamStretch,"fresh presentation defaults");
    require(p->metaObject()->indexOfProperty("beamNetworkMode")<0,"experimental network setting removed");
    for(const QVariant& oldValue : {QVariant(0),QVariant(1),QVariant(2),QVariant("invalid")}) {
        QSettings().setValue("beamnetworkmode",oldValue);p->reload();
        require(p->packetSize==0,"legacy profile does not change packet override");
        p->save();require(!QSettings().contains("beamnetworkmode"),"obsolete profile removed on settings save");
    }
    p->beamOverlayButton=false;p->beamStretch=true;p->save();p->reload();require(!p->beamOverlayButton&&p->beamStretch,"overlay/stretch persist");
    p->setBeamMode(StreamingPreferences::BM_FULL);require(!p->beamOverlayButton&&p->beamStretch,"shared Full settings");
    p->setBeamMode(StreamingPreferences::BM_WORK);require(!p->beamOverlayButton&&p->beamStretch,"shared Work settings");
    SDL_Rect src{0,0,1920,1080},dst{0,0,1280,1024};beamFitVideo(&src,&dst,false);
    require(dst.x==0&&dst.y==152&&dst.w==1280&&dst.h==720,"4:3 client letterboxes 16:9 stream");
    dst={0,0,1280,1024};beamFitVideo(&src,&dst,true);require(dst.y==0&&dst.w==1280&&dst.h==1024,"stretch fills destination");
    // Absolute input uses this rectangle: center/corners still map to the host.
    require((640-dst.x)*src.w/dst.w==960&&(512-dst.y)*src.h/dst.h==540,"stretched absolute input center");
    require((dst.w-dst.x)*src.w/dst.w==1920,"stretched right edge");
    src={0,0,1200,1920};dst={10,20,900,600};beamFitVideo(&src,&dst,false);require(dst.w==375&&dst.h==600&&dst.x==272,"portrait letterboxing offset");
    dst={10,20,900,600};beamFitVideo(&src,&dst,true);require(dst.x==10&&dst.y==20&&dst.w==900&&dst.h==600,"portrait stretch offset");
    auto mac=QByteArray::fromHex("024455667788");auto packet=beamWakePacket(mac);
    require(packet.size()==102&&packet.left(6)==QByteArray(6,char(0xff)),"standard WOL header");
    for(int i=0;i<16;i++)require(packet.mid(6+6*i,6)==mac,"16 complete MAC copies");
    require(beamWakePacket({}).isEmpty()&&beamWakePacket(mac.left(5)).isEmpty()&&beamWakePacket(QByteArray(6,char(0))).isEmpty()&&beamWakePacket(QByteArray::fromHex("FFFFFFFFFFFF")).isEmpty(),"invalid MAC rejected");
    require(!beamWakeSent(-1)&&!beamWakeSent(0)&&!beamWakeSent(101)&&beamWakeSent(102),"failed/partial UDP send never succeeds");
    QUdpSocket receiver,sender;require(receiver.bind(QHostAddress::LocalHost,0),"own loopback UDP socket");
    require(beamWakeSent(sender.writeDatagram(packet,QHostAddress::LocalHost,receiver.localPort())),"real loopback magic packet send");
    require(receiver.waitForReadyRead(2000),"receive own magic packet");QByteArray received(102,char(0));receiver.readDatagram(received.data(),received.size());require(received==packet,"real UDP payload intact");
    QString err;auto targets=BeamDiscovery::expandTargets("192.168.7.14/24,192.168.7.1",err);
    require(BeamDiscovery::localTarget(QHostAddress("192.168.7.14"),24)=="192.168.7.0/24","local subnet normalized");
    require(BeamDiscovery::localTarget(QHostAddress("10.8.4.29"),8)=="10.8.4.0/24","large local network bounded to current /24");
    require(BeamDiscovery::localTarget(QHostAddress("172.16.7.10"),32)=="172.16.7.10/32","single address retained");
    for(auto address:{"127.0.0.1","26.12.1.5","100.64.1.8","8.8.8.8","::1","ff02::1"})
        require(BeamDiscovery::localTarget(QHostAddress(address),24).isEmpty(),"automatic refresh excludes public/VPN/IPv6 ranges");
    require(BeamDiscovery::localTarget(QHostAddress("192.168.1.4"),-1).isEmpty(),"unknown interface prefix excluded");
    require(err.isEmpty()&&targets.size()==254&&targets.first()=="192.168.7.1"&&targets.last()=="192.168.7.254","CIDR normalization/dedup/network-broadcast skipped");
    for(auto invalid:{"26.0.0.0/8","100.64.0.0/10","192.168.1.0/33","not-an-IP","255.255.255.255","224.0.0.1"})require(BeamDiscovery::expandTargets(invalid,err).isEmpty()&&!err.isEmpty(),"unsafe/huge/invalid targets rejected");
    require(BeamDiscovery::expandTargets("100.80.1.7/32,100.92.4.8",err).size()==2&&err.isEmpty(),"Tailscale /32/peer list supported");
    require(BeamDiscovery::expandTargets("192.168.1.0/31",err).size()==2,"RFC3021 endpoints retained");
    require(BeamDiscovery::expandTargets("192.168.0.0/22,192.168.4.0/22",err).isEmpty()&&!err.isEmpty(),"combined range bounded");
    FakeMdns transport;QMdnsEngine::Browser browser(&transport,BeamDiscoveryService);int services=0;quint16 advertised=0;
    QObject::connect(&browser,&QMdnsEngine::Browser::serviceAdded,[&](const QMdnsEngine::Service&s){services++;advertised=s.port();});
    auto advertise=[&](const QByteArray&type,quint16 port){
        QByteArray instance="BeamTest."+type;QMdnsEngine::Record ptr,srv;
        ptr.setName(type);ptr.setType(QMdnsEngine::PTR);ptr.setTarget(instance);ptr.setTtl(120);
        srv.setName(instance);srv.setType(QMdnsEngine::SRV);srv.setTarget("BeamTest.local.");srv.setPort(port);srv.setTtl(120);
        QMdnsEngine::Message message;message.setResponse(true);message.addRecord(ptr);message.addRecord(srv);transport.deliver(message);
    };
    advertise("_printer._tcp.local.",9100);require(services==0,"unrelated mDNS service ignored");
    advertise("_nvstream._tcp.local.",49000);require(services==1&&advertised==49000,"Moonlight standard mDNS and custom port resolve");
    QTcpServer http;require(http.listen(QHostAddress::LocalHost,0),"own HTTP loopback server");
    QByteArray body="<root status_code=\"200\"><hostname>Beam Unit</hostname><uniqueid>test-uuid</uniqueid><BeamServer>1</BeamServer></root>";
    int hits=0;
    QObject::connect(&http,&QTcpServer::newConnection,[&]{while(http.hasPendingConnections()){
        auto*s=http.nextPendingConnection();QObject::connect(s,&QTcpSocket::disconnected,s,&QObject::deleteLater);
        QObject::connect(s,&QTcpSocket::readyRead,s,[&,s]{auto request=s->readAll();if(!request.contains("\r\n\r\n"))return;hits++;
            s->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body);s->disconnectFromHost();});
    }});
    BeamDiscovery discovery;int found=0;
    QObject::connect(&discovery,&BeamDiscovery::found,[&](const QString& name,const QHostAddress& address,quint16 port){
        require(name=="Beam Unit"&&address==QHostAddress::LocalHost&&port==http.serverPort(),"found carries verified discovery response address and custom port");found++;
    });
    discovery.start("127.0.0.1,127.0.0.1",http.serverPort());spin([&]{return !discovery.busy();});
    require(found==1,"new-device signal emitted once per unique host");
    require(hits==1&&discovery.results().size()==1&&discovery.results()[0].toMap()["name"]=="Beam Unit","real unicast discovery with custom port");
    body="<root status_code=\"200\"><hostname>Other</hostname><uniqueid>other</uniqueid></root>";
    discovery.start("127.0.0.1",http.serverPort());spin([&]{return !discovery.busy();});require(discovery.results().isEmpty(),"non-Beam host excluded");
    body="<root status_code=\"200\"><hostname>Other</hostname><uniqueid>other</uniqueid><BeamServer>0</BeamServer></root>";
    discovery.start("127.0.0.1",http.serverPort());spin([&]{return !discovery.busy();});require(discovery.results().isEmpty()&&found==1,"disabled Beam marker never announces a device");
    body="broken <xml";discovery.start("127.0.0.1",http.serverPort());spin([&]{return !discovery.busy();});require(discovery.results().isEmpty(),"malformed response excluded");
    discovery.start("127.0.0.1",0);require(!discovery.busy()&&!discovery.error().isEmpty(),"invalid port rejected");
    discovery.start("127.0.0.1/32",http.serverPort());discovery.cancel();require(!discovery.busy(),"search cancellation aborts own requests");
    const int previousFound=found;QThread::msleep(30);QCoreApplication::processEvents();require(found==previousFound,"cancel cannot add late results");
    puts("DISCOVERY/PRESENTATION/WOL PASS: real loopback HTTP/UDP, mock mDNS standard/custom port, bounded targets, persistence, geometry/input, send failures");
}
