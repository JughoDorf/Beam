package com.limelight.beam;

import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.LimelightCryptoProvider;
import org.bouncycastle.asn1.x500.X500Name;
import org.bouncycastle.cert.jcajce.JcaX509v3CertificateBuilder;
import org.bouncycastle.cert.jcajce.JcaX509CertificateConverter;
import org.bouncycastle.operator.jcajce.JcaContentSignerBuilder;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.URLDecoder;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.security.*;
import java.security.cert.X509Certificate;
import java.util.*;
import javax.net.ssl.*;
import static org.junit.Assert.*;

/** A private loopback TLS server implements the Beam handshake, never contacting a real PC. */
public class BeamApiTest {
    private TestServer server;
    private BeamApi api;
    private Identity host, device;
    private byte[] aes, challenge, proof, secret, passwordKey;
    private final byte[] userSalt = "0123456789abcdef".getBytes(StandardCharsets.US_ASCII);
    private final String password = "Пароль🔑 & +";
    private boolean authenticated, wrongCertificate, hugePreview;
    private int accepted;
    private final java.util.concurrent.atomic.AtomicInteger connections=new java.util.concurrent.atomic.AtomicInteger();
    private final java.util.List<String> networkQueries=new java.util.concurrent.CopyOnWriteArrayList<>();
    private volatile boolean oversizedNetwork, holdNetwork;
    private volatile int networkStatus;
    private static final String EPOCH="0123456789abcdef0123456789abcdef";
    private String clipboard = "Текст\r\nBeam", view;
    private int failureStatus, xmlFailureStatus;
    private java.util.concurrent.CountDownLatch arrived, release;
    @Before public void setup() throws Exception {
        host = new Identity(); device = new Identity(); secret=BeamCrypto.random(16);
        passwordKey=BeamCrypto.passwordKey(password.toCharArray(),userSalt,1000);
        KeyStore keys=KeyStore.getInstance("PKCS12"); keys.load(null);
        keys.setKeyEntry("host",host.key.getPrivate(),"test".toCharArray(),new java.security.cert.Certificate[]{host.cert});
        KeyManagerFactory km=KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm()); km.init(keys,"test".toCharArray());
        X509TrustManager trust=new X509TrustManager() {
            public X509Certificate[] getAcceptedIssuers(){return new X509Certificate[]{device.cert};}
            public void checkServerTrusted(X509Certificate[] chain,String auth) throws java.security.cert.CertificateException {throw new java.security.cert.CertificateException();}
            public void checkClientTrusted(X509Certificate[] chain,String auth) throws java.security.cert.CertificateException {if (!chain[0].equals(device.cert)) throw new java.security.cert.CertificateException();}
        };
        SSLContext tls=SSLContext.getInstance("TLS"); tls.init(km.getKeyManagers(),new TrustManager[]{trust},null);
        server=new TestServer(tls); server.start();
        ComputerDetails pc=new ComputerDetails(); pc.activeAddress=new ComputerDetails.AddressTuple("127.0.0.1",server.socket.getLocalPort()); pc.httpsPort=server.socket.getLocalPort();
        api=new BeamApi(pc,device);
    }
    @After public void cleanup() { if(api!=null) api.close(); if(server!=null) server.close(); }
    private void handle(TestExchange exchange) throws Exception {
        Map<String,String> args=new HashMap<>();
        String query=exchange.getRequestURI().getRawQuery();
        if(query!=null) for(String item:query.split("&")){String[] parts=item.split("=",2);args.put(parts[0],parts.length==2 ? URLDecoder.decode(parts[1],"UTF-8") : "");}
        String path=exchange.getRequestURI().getPath();
        if ("/serverinfo".equals(path)) {
            if (arrived != null) { arrived.countDown(); release.await(5, java.util.concurrent.TimeUnit.SECONDS); }
            if (failureStatus != 0) { reply(exchange, "untrusted password=private payload", failureStatus); return; }
            if (xmlFailureStatus != 0) { reply(exchange, "<root status_code=\"" + xmlFailureStatus + "\" status_message=\"private token\"/>", 200); return; }
        }
        if("/pair".equals(path)) {
            String value;
            if("getservercert".equals(args.get("phrase"))) {
                assertEquals("пользователь + &",args.get("beamuser"));
                assertFalse(query.contains(password)); assertFalse(args.containsKey("beampass"));
                aes=Arrays.copyOf(BeamCrypto.hash(BeamCrypto.concat(BeamCrypto.unhex(args.get("salt")),BeamCrypto.hex(passwordKey).getBytes(StandardCharsets.US_ASCII))),16);
                value="<plaincert>"+BeamCrypto.hex((wrongCertificate ? device : host).getPemEncodedClientCertificate())+"</plaincert><beamsalt>"+BeamCrypto.hex(userSalt)+"</beamsalt><beamiterations>1000</beamiterations>";
            } else if(args.containsKey("clientchallenge")) {
                byte[] random=BeamCrypto.aes(BeamCrypto.unhex(args.get("clientchallenge")),aes,false); challenge=BeamCrypto.random(16);
                byte[] response=BeamCrypto.concat(BeamCrypto.hash(BeamCrypto.concat(random,host.cert.getSignature(),secret)),challenge);
                value="<challengeresponse>"+BeamCrypto.hex(BeamCrypto.aes(response,aes,true))+"</challengeresponse>";
            } else if(args.containsKey("serverchallengeresp")) {
                proof=BeamCrypto.aes(BeamCrypto.unhex(args.get("serverchallengeresp")),aes,false);
                Signature signature=Signature.getInstance("SHA256withRSA"); signature.initSign(host.key.getPrivate()); signature.update(secret);
                value="<pairingsecret>"+BeamCrypto.hex(BeamCrypto.concat(secret,signature.sign()))+"</pairingsecret>";
            } else if(args.containsKey("clientpairingsecret")) {
                byte[] signed=BeamCrypto.unhex(args.get("clientpairingsecret")), clientSecret=Arrays.copyOf(signed,16);
                assertArrayEquals(BeamCrypto.hash(BeamCrypto.concat(challenge,device.cert.getSignature(),clientSecret)),proof);
                Signature verifier=Signature.getInstance("SHA256withRSA"); verifier.initVerify(device.cert); verifier.update(clientSecret);
                assertTrue(verifier.verify(Arrays.copyOfRange(signed,16,signed.length))); authenticated=true; accepted++; value="";
            } else { assertTrue(authenticated); value=""; }
            reply(exchange,"<root status_code=\"200\"><paired>1</paired>"+value+"</root>",200);
        } else if("/applist".equals(path)) {
            assertTrue(authenticated);
            reply(exchange,"<root status_code=\"200\"><App><ID>100</ID><AppTitle>Экран &amp; 1</AppTitle><BeamWidth>1920</BeamWidth><BeamHeight>1080</BeamHeight><BeamRefresh>240</BeamRefresh><BeamPrimary>1</BeamPrimary></App><App><ID>101</ID><AppTitle>Виртуальный</AppTitle><BeamVirtual>1</BeamVirtual></App><App><ID>102</ID><BeamAll>1</BeamAll></App></root>",200);
        } else if("/beam/mode".equals(path)) { assertTrue(authenticated); view=args.get("view"); reply(exchange,"<root status_code=\"200\"/>",200); }
        else if("/actions/clipboard".equals(path)) { assertTrue(authenticated); if("POST".equals(exchange.getRequestMethod())) clipboard=new String(exchange.body,StandardCharsets.UTF_8); reply(exchange,clipboard,200); }
        else if("/beam/network".equals(path)) {
            assertTrue(authenticated);assertNotNull(args.get("uniqueid"));networkQueries.add(query);
            if(holdNetwork) { arrived.countDown();release.await(5,java.util.concurrent.TimeUnit.SECONDS); }
            if(networkStatus!=0) { reply(exchange,"private payload",networkStatus);return; }
            if(oversizedNetwork) { reply(exchange,new String(new char[4097]),200);return; }
            byte[] bytes=("<root status_code=\"200\"><network_version>1</network_version><network_ready>1</network_ready>"+
                "<network_supported>1</network_supported><network_epoch>"+EPOCH+"</network_epoch></root>").getBytes(StandardCharsets.UTF_8);
            exchange.connection.getOutputStream().write(("HTTP/1.1 200 OK\r\nContent-Length: "+bytes.length+
                "\r\nConnection: keep-alive\r\nContent-Type: text/xml\r\n\r\n").getBytes(StandardCharsets.US_ASCII));
            exchange.getResponseBody().write(bytes);exchange.getResponseBody().flush();
        }
        else if("/beam/preview".equals(path)) {
            char[] large=new char[128*1024+1]; Arrays.fill(large,'x');
            reply(exchange,hugePreview ? new String(large) : "invalid JPEG",200);
        }
        else reply(exchange,"<root status_code=\"200\"/>",200);
    }
    private static void reply(TestExchange exchange,String text,int status) throws IOException {
        byte[] bytes=text.getBytes(StandardCharsets.UTF_8);exchange.sendResponseHeaders(status,bytes.length);exchange.getResponseBody().write(bytes);exchange.close();
    }
    @Test public void unicodeLoginScreensModeAndClipboard() throws Exception {
        char[] entered=password.toCharArray(); assertEquals(host.cert,api.login("пользователь + &",entered));
        for(char c:entered) assertEquals('\0',c); assertEquals(1,accepted);
        List<BeamApi.Screen> screens=api.screens(); assertEquals(2,screens.size()); assertEquals("Экран & 1",screens.get(0).title); assertEquals(240,screens.get(0).refresh); assertTrue(screens.get(1).virtual);
        api.viewOnly(true); assertEquals("1",view); api.viewOnly(false); assertEquals("0",view);
        api.clipboard("Привет\n🌍"); assertEquals("Привет\n🌍",api.clipboard()); assertNull(api.preview(100));
    }
    @Test public void wrongPasswordCannotCompletePairing() throws Exception {
        char[] entered="wrong".toCharArray(); try {api.login("пользователь + &",entered);fail();}catch(IOException expected){assertTrue(expected.getMessage().contains("пароль"));}
        assertEquals(0,accepted); for(char c:entered) assertEquals('\0',c);
    }
    @Test public void tlsCertificateMustMatchReportedCertificate() throws Exception {
        wrongCertificate=true; try {api.login("пользователь + &",password.toCharArray());fail();}catch(IOException expected){assertTrue(expected.getMessage().contains("Сертификат"));} assertEquals(0,accepted);
    }
    @Test public void rejectOversizedPreviewsAndXmlEntities() throws Exception {
        api.login("пользователь + &",password.toCharArray()); hugePreview=true; try{api.preview(100);fail();}catch(IOException expected){}
        try{BeamApi.tag("<!DOCTYPE root [<!ENTITY x SYSTEM 'file:///private'>]><root>&x;</root>","root");fail();}catch(IOException expected){}
    }
    @Test public void statusErrorsAreTypedWithoutServerPayload() throws Exception {
        api.login("пользователь + &", password.toCharArray());
        failureStatus = 403;
        try { api.serverInfo(); fail(); } catch (BeamErrors.Status error) { assertEquals(403, error.code); assertFalse(error.getMessage().contains("private")); }
        failureStatus = 0; xmlFailureStatus = 401;
        try { api.serverInfo(); fail(); } catch (BeamErrors.Status error) { assertEquals(401, error.code); assertFalse(error.getMessage().contains("private")); }
    }
    @Test public void closingApiCancelsInflightAndFutureRequests() throws Exception {
        api.login("пользователь + &", password.toCharArray());
        arrived = new java.util.concurrent.CountDownLatch(1); release = new java.util.concurrent.CountDownLatch(1);
        java.util.concurrent.ExecutorService worker = java.util.concurrent.Executors.newSingleThreadExecutor();
        try {
            java.util.concurrent.Future<Boolean> request = worker.submit(() -> { try { api.serverInfo(); return false; } catch (IOException expected) { return true; } });
            assertTrue(arrived.await(3, java.util.concurrent.TimeUnit.SECONDS)); api.close();
            assertTrue(request.get(2, java.util.concurrent.TimeUnit.SECONDS));
            try { api.serverInfo(); fail(); } catch (IOException expected) {}
        } finally { release.countDown(); worker.shutdownNow(); }
    }
    @Test public void networkFeedbackIsPinnedBoundedAndKeepsTlsConnection() throws Exception {
        api.login("пользователь + &",password.toCharArray());int before=connections.get();
        BeamApi.NetworkState state=api.networkFeedback("hello=1");
        assertTrue(state.ready && state.supported);assertEquals(EPOCH,state.epoch);
        for(int i=0;i<3;i++) api.networkFeedback("epoch="+EPOCH+"&rtt=10&frames=60&lost=0&decode_us=1000&poor=0");
        assertEquals(before+1,connections.get());assertEquals(4,networkQueries.size());
        assertTrue(networkQueries.get(0).contains("hello=1"));
        oversizedNetwork=true;
        try { api.networkFeedback("hello=1");fail(); } catch(IOException expected) {}
        oversizedNetwork=false;networkStatus=409;
        try { api.networkFeedback("hello=1");fail(); } catch(BeamErrors.Status expected) {assertEquals(409,expected.code);}
        networkStatus=0;assertTrue(api.networkFeedback("hello=1").supported);
    }
    @Test public void networkCancellationLeavesOverlayApiUsable() throws Exception {
        api.login("пользователь + &",password.toCharArray());
        arrived=new java.util.concurrent.CountDownLatch(1);release=new java.util.concurrent.CountDownLatch(1);holdNetwork=true;
        java.util.concurrent.ExecutorService worker=java.util.concurrent.Executors.newSingleThreadExecutor();
        try {
            java.util.concurrent.Future<Boolean> request=worker.submit(() -> {try {api.networkFeedback("hello=1");return false;}catch(Exception expected){return true;}});
            assertTrue(arrived.await(3,java.util.concurrent.TimeUnit.SECONDS));api.cancelNetworkFeedback();
            assertTrue(request.get(2,java.util.concurrent.TimeUnit.SECONDS));
            holdNetwork=false;release.countDown();assertEquals(2,api.screens().size());
        } finally {release.countDown();worker.shutdownNow();}
    }
    private final class TestServer {
        final SSLServerSocket socket;
        TestServer(SSLContext tls) throws Exception { socket=(SSLServerSocket)tls.getServerSocketFactory().createServerSocket(0,16,java.net.InetAddress.getByName("127.0.0.1")); socket.setNeedClientAuth(true); }
        void start() {
            Thread thread=new Thread(() -> {
                while(!socket.isClosed()) try {
                    SSLSocket connection=(SSLSocket)socket.accept(); connections.incrementAndGet();connection.setSoTimeout(15000);
                    Thread request=new Thread(() -> {
                        try(connection) { while(!connection.isClosed()) handle(new TestExchange(connection)); }
                        catch(java.io.EOFException expected) { /* Keep-alive peer closed normally. */ }
                        catch(Throwable error) { if(!socket.isClosed()) error.printStackTrace(); }
                    }); request.setDaemon(true); request.start();
                    Thread watchdog=new Thread(() -> {
                        try { Thread.sleep(4000); } catch(InterruptedException ignored) { return; }
                        if(request.isAlive()) System.out.println("Slow Beam TLS fixture: " + Arrays.toString(request.getStackTrace()));
                    }); watchdog.setDaemon(true); watchdog.start();
                } catch(IOException error) { if(!socket.isClosed()) throw new RuntimeException(error); }
            }); thread.setDaemon(true); thread.start();
        }
        void close() { try {socket.close();} catch(IOException ignored){} }
    }
    private static final class TestExchange {
        final SSLSocket connection; final String method; final java.net.URI uri; final byte[] body;
        TestExchange(SSLSocket connection) throws Exception {
            this.connection=connection; java.io.InputStream input=new java.io.BufferedInputStream(connection.getInputStream());
            String[] request=line(input).split(" "); method=request[0]; uri=java.net.URI.create(request[1]);
            System.out.println("Beam TLS fixture: " + method + " " + uri.getPath());
            String header; int length=0;
            while(!(header=line(input)).isEmpty()) if(header.toLowerCase(Locale.ROOT).startsWith("content-length:")) length=Integer.parseInt(header.substring(15).trim());
            System.out.println("Beam TLS fixture headers complete; body bytes: " + length);
            if(length>65536) throw new IOException("Oversized test request");
            body=new byte[length]; new java.io.DataInputStream(input).readFully(body);
        }
        java.net.URI getRequestURI(){return uri;} String getRequestMethod(){return method;}
        java.io.InputStream getRequestBody(){return new java.io.ByteArrayInputStream(body);}
        java.io.OutputStream getResponseBody() throws IOException{return connection.getOutputStream();}
        void sendResponseHeaders(int status,int length) throws IOException{connection.getOutputStream().write(("HTTP/1.1 "+status+" OK\r\nContent-Length: "+length+"\r\nConnection: close\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n").getBytes(StandardCharsets.US_ASCII));}
        void close() throws IOException{connection.close();}
        static String line(java.io.InputStream input) throws IOException{
            java.io.ByteArrayOutputStream bytes=new java.io.ByteArrayOutputStream(); int value;
            while((value=input.read())!=-1 && value!=10){if(value!=13)bytes.write(value);if(bytes.size()>8192)throw new IOException("Oversized test header");}
            if(value==-1 && bytes.size()==0)throw new java.io.EOFException(); return bytes.toString("US-ASCII");
        }
    }
    static final class Identity implements LimelightCryptoProvider {
        final KeyPair key; final X509Certificate cert;
        Identity() throws Exception {
            KeyPairGenerator generator=KeyPairGenerator.getInstance("RSA");generator.initialize(2048);key=generator.generateKeyPair();
            X500Name name=new X500Name("CN=Beam loopback test only"); long now=System.currentTimeMillis();
            cert=new JcaX509CertificateConverter().getCertificate(new JcaX509v3CertificateBuilder(name,new BigInteger(64,new SecureRandom()),new Date(now-60000),new Date(now+3600000),name,key.getPublic()).build(new JcaContentSignerBuilder("SHA256withRSA").build(key.getPrivate())));
        }
        public X509Certificate getClientCertificate(){return cert;} public PrivateKey getClientPrivateKey(){return key.getPrivate();}
        public String encodeBase64String(byte[] bytes){return Base64.getEncoder().encodeToString(bytes);}
        public byte[] getPemEncodedClientCertificate(){try{return ("-----BEGIN CERTIFICATE-----\n"+Base64.getMimeEncoder(64,new byte[]{10}).encodeToString(cert.getEncoded())+"\n-----END CERTIFICATE-----\n").getBytes(StandardCharsets.US_ASCII);}catch(Exception e){throw new RuntimeException(e);}}
    }
}
