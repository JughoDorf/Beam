package com.limelight.beam;

import com.limelight.nvstream.http.ClientDeviceIdentity;
import com.limelight.nvstream.http.ComputerDetails;
import com.limelight.nvstream.http.LimelightCryptoProvider;
import com.limelight.nvstream.http.NvHTTP;
import android.os.Build;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.NodeList;
import javax.xml.parsers.DocumentBuilderFactory;
import org.xml.sax.InputSource;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.StringReader;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.Principal;
import java.security.PrivateKey;
import java.security.Signature;
import java.security.MessageDigest;
import java.security.cert.CertificateException;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.TimeUnit;
import javax.net.ssl.KeyManager;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509KeyManager;
import javax.net.ssl.X509TrustManager;
import okhttp3.HttpUrl;
import okhttp3.ConnectionPool;
import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.RequestBody;
import okhttp3.Response;
import okhttp3.MediaType;

/** Separate bounded control requests; the original streaming path never uses this client. */
public final class BeamApi {
    private final HttpUrl base;
    private final LimelightCryptoProvider crypto;
    private final OkHttpClient client;
    private final X509TrustManager trust;
    private final X509KeyManager keys;
    private final String pairingId;
    private volatile X509Certificate pinned;
    private volatile boolean firstLoginRequest;
    private volatile X509Certificate observed;
    private volatile boolean closed;
    private final java.util.Set<okhttp3.Call> calls = java.util.Collections.newSetFromMap(new java.util.concurrent.ConcurrentHashMap<>());

    public BeamApi(ComputerDetails pc, LimelightCryptoProvider crypto) throws IOException {
        this.crypto = crypto;
        if (pc.activeAddress == null) throw new java.net.ConnectException("Beam address unavailable");
        try { pairingId = BeamCrypto.hex(BeamCrypto.hash(crypto.getClientCertificate().getEncoded())).substring(0, 32); }
        catch (Exception e) { throw new IOException("Не удалось прочитать сертификат клиента", e); }
        pinned = pc.serverCert;
        base = pc.httpsPort > 0 ? new HttpUrl.Builder().scheme("https").host(pc.activeAddress.address).port(pc.httpsPort).build()
                : new NvHTTP(pc.activeAddress, 0, "", pc.serverCert, crypto).getHttpsUrl(true);
        trust = new X509TrustManager() {
            public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }
            public void checkClientTrusted(X509Certificate[] chain, String auth) throws CertificateException { throw new CertificateException(); }
            public void checkServerTrusted(X509Certificate[] chain, String auth) throws CertificateException {
                if (chain.length != 1) throw new CertificateException("Ожидался сертификат Beam");
                if (pinned != null && !pinned.equals(chain[0])) throw new CertificateException("Сертификат сервера изменился");
                if (pinned == null && !firstLoginRequest) throw new CertificateException("Требуется вход Beam");
                observed = chain[0];
            }
        };
        keys = new X509KeyManager() {
            public String chooseClientAlias(String[] types, Principal[] issuers, Socket socket) { return "Beam"; }
            public String chooseServerAlias(String type, Principal[] issuers, Socket socket) { return null; }
            public X509Certificate[] getCertificateChain(String alias) { return new X509Certificate[]{crypto.getClientCertificate()}; }
            public PrivateKey getPrivateKey(String alias) { return crypto.getClientPrivateKey(); }
            public String[] getClientAliases(String type, Principal[] issuers) { return new String[]{"Beam"}; }
            public String[] getServerAliases(String type, Principal[] issuers) { return null; }
        };
        client = new OkHttpClient.Builder()
                    .connectionPool(new ConnectionPool(0, 1, TimeUnit.MILLISECONDS))
                    .hostnameVerifier((host, session) -> {
                        try { return observed != null && session.getPeerCertificates()[0].equals(observed); }
                        catch (Exception e) { return false; }
                    }).connectTimeout(4, TimeUnit.SECONDS).readTimeout(6, TimeUnit.SECONDS)
                    .callTimeout(10, TimeUnit.SECONDS).followRedirects(false).followSslRedirects(false)
                    .proxy(java.net.Proxy.NO_PROXY).build();
    }

    public synchronized void close() {
        closed = true;
        cancelNetworkFeedback();
        for (okhttp3.Call call : calls) call.cancel();
        client.dispatcher().cancelAll(); client.connectionPool().evictAll();
    }

    public static final class NetworkState {
        public final boolean ready, supported;
        public final String epoch;
        NetworkState(Element root) throws IOException {
            if (!"root".equals(root.getTagName()) || !"200".equals(root.getAttribute("status_code")))
                throw new BeamErrors.Status(number(root.getAttribute("status_code")));
            if (!"1".equals(value(root,"network_version"))) throw new IOException("Network protocol unavailable");
            ready="1".equals(value(root,"network_ready"));supported="1".equals(value(root,"network_supported"));
            epoch=value(root,"network_epoch");
        }
        private static String value(Element root,String key) {
            NodeList nodes=root.getElementsByTagName(key);return nodes.getLength()==0?"":nodes.item(0).getTextContent();
        }
    }
    private OkHttpClient networkClient;
    private final java.util.Set<okhttp3.Call> networkCalls = java.util.Collections.newSetFromMap(new java.util.concurrent.ConcurrentHashMap<>());
    public synchronized void cancelNetworkFeedback() {
        for (okhttp3.Call call:networkCalls) call.cancel();
        if (networkClient!=null) networkClient.connectionPool().evictAll();
        networkClient=null;
    }
    public NetworkState networkFeedback(String query) throws Exception {
        final OkHttpClient dedicated;
        synchronized(this) {
            if(closed) throw new IOException("Beam closed");
            if(networkClient==null) networkClient=requestClient().newBuilder()
                    .connectionPool(new ConnectionPool(1,30,TimeUnit.SECONDS)).retryOnConnectionFailure(false)
                    .connectTimeout(1500,TimeUnit.MILLISECONDS).readTimeout(1500,TimeUnit.MILLISECONDS)
                    .writeTimeout(1500,TimeUnit.MILLISECONDS).callTimeout(2500,TimeUnit.MILLISECONDS).build();
            dedicated=networkClient;
        }
        HttpUrl url=base.newBuilder().addPathSegments("beam/network").encodedQuery(query)
                .addQueryParameter("uniqueid",pairingId).build();
        okhttp3.Call call=dedicated.newCall(new Request.Builder().url(url).build());
        synchronized(this) {
            if(closed) throw new IOException("Beam closed");
            calls.add(call);networkCalls.add(call);
        }
        try(Response response=call.execute()) {
            if(!response.isSuccessful()) throw new BeamErrors.Status(response.code());
            if(response.body()==null || response.body().contentLength()>4096) throw new IOException("Invalid network response");
            ByteArrayOutputStream bytes=new ByteArrayOutputStream();byte[] buffer=new byte[512];int count;
            while((count=response.body().byteStream().read(buffer))!=-1) {
                if(bytes.size()+count>4096) throw new IOException("Invalid network response");bytes.write(buffer,0,count);
            }
            return new NetworkState(document(bytes.toString("UTF-8")).getDocumentElement());
        } catch(IOException e) {
            // Reconnect with a fresh TLS context, preserving the Pixel/mTLS fix.
            synchronized(this) { if(networkClient==dedicated) { dedicated.connectionPool().evictAll();networkClient=null; } }
            throw e;
        } finally {calls.remove(call);networkCalls.remove(call);}
    }

    private OkHttpClient requestClient() throws IOException {
        try {
            // Match NvHTTP's fresh-context policy. Older Beam/Sunshine servers do
            // not set an mTLS session ID context and reject resumed TLS sessions.
            // Keep pinning and client authentication for every new connection.
            SSLContext context = SSLContext.getInstance("TLS");
            context.init(new KeyManager[]{keys}, new TrustManager[]{trust}, null);
            return client.newBuilder().sslSocketFactory(context.getSocketFactory(), trust).build();
        } catch (Exception e) {
            throw new IOException("Не удалось создать защищённое соединение", e);
        }
    }

    private byte[] request(String path, String query, byte[] post, int limit) throws IOException {
        if (closed) throw new IOException("Запрос Beam отменён");
        HttpUrl url = base.newBuilder().addPathSegments(path).encodedQuery(query)
                .addQueryParameter("uniqueid", pairingId).addQueryParameter("uuid", UUID.randomUUID().toString()).build();
        Request.Builder builder = new Request.Builder().url(url);
        if (post != null) builder.post(RequestBody.create(post, MediaType.get("text/plain; charset=utf-8")));
        okhttp3.Call call = requestClient().newCall(builder.build());
        synchronized (this) {
            if (closed) throw new IOException("Запрос Beam отменён");
            calls.add(call);
        }
        try (Response response = call.execute()) {
            if (!response.isSuccessful()) throw new BeamErrors.Status(response.code());
            if (response.body() == null || response.body().contentLength() > limit) throw new IOException("Слишком большой ответ Beam");
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            byte[] buffer = new byte[4096];
            int count;
            while ((count = response.body().byteStream().read(buffer)) != -1) {
                if (output.size() + count > limit) throw new IOException("Слишком большой ответ Beam");
                output.write(buffer, 0, count);
            }
            return output.toByteArray();
        } finally { calls.remove(call); }
    }

    private String xml(String path, String query) throws Exception {
        String response = new String(request(path, query, null, 256 * 1024), StandardCharsets.UTF_8);
        Element root = document(response).getDocumentElement();
        if (!"root".equals(root.getTagName())) throw new IOException("Некорректный ответ Beam");
        if (!"200".equals(root.getAttribute("status_code"))) {
            throw new BeamErrors.Status(number(root.getAttribute("status_code")));
        }
        return response;
    }

    private static Document document(String xml) throws Exception {
        if (xml.length() > 256 * 1024 || xml.contains("<!DOCTYPE") || xml.contains("<!ENTITY")) throw new IOException("Некорректный XML Beam");
        DocumentBuilderFactory factory = DocumentBuilderFactory.newInstance();
        factory.setExpandEntityReferences(false);
        return factory.newDocumentBuilder().parse(new InputSource(new StringReader(xml)));
    }

    public static String tag(String xml, String name) throws Exception {
        NodeList nodes = document(xml).getElementsByTagName(name);
        return nodes.getLength() == 0 ? "" : nodes.item(0).getTextContent();
    }

    public static int number(String text) { try { return Integer.parseInt(text); } catch (Exception e) { return 0; } }

    public X509Certificate login(String user, char[] password) throws Exception {
        byte[] aesKey = null, passwordKey = null;
        try {
            byte[] salt = BeamCrypto.random(16);
            String device = "devicename=" + ClientDeviceIdentity.encodedName(Build.MANUFACTURER, Build.MODEL) + "&updateState=1&";
            String encodedUser = new HttpUrl.Builder().scheme("https").host("beam.invalid").addQueryParameter("beamuser", user).build().encodedQuery();
            firstLoginRequest = true;
            String first;
            try { first = xml("pair", device + "phrase=getservercert&salt=" + BeamCrypto.hex(salt) + "&clientcert=" + BeamCrypto.hex(crypto.getPemEncodedClientCertificate()) + "&" + encodedUser); }
            finally { firstLoginRequest = false; }
            requirePaired(first);
            X509Certificate reported = (X509Certificate) CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(BeamCrypto.unhex(tag(first, "plaincert"))));
            if (!reported.equals(observed)) throw new IOException("Сертификат TLS не совпадает с ответом Beam", new CertificateException());
            pinned = reported;
            passwordKey = BeamCrypto.passwordKey(password, BeamCrypto.unhex(tag(first, "beamsalt")), number(tag(first, "beamiterations")));
            aesKey = Arrays.copyOf(BeamCrypto.hash(BeamCrypto.concat(salt, BeamCrypto.hex(passwordKey).getBytes(StandardCharsets.US_ASCII))), 16);
            byte[] challenge = BeamCrypto.random(16);
            String answer = xml("pair", device + "clientchallenge=" + BeamCrypto.hex(BeamCrypto.aes(challenge, aesKey, true)));
            requirePaired(answer);
            byte[] response = BeamCrypto.aes(BeamCrypto.unhex(tag(answer, "challengeresponse")), aesKey, false);
            if (response.length != 48) throw new IOException("Некорректная проверка входа Beam");
            byte[] secret = BeamCrypto.random(16);
            byte[] proof = BeamCrypto.hash(BeamCrypto.concat(Arrays.copyOfRange(response, 32, 48), crypto.getClientCertificate().getSignature(), secret));
            String signed = xml("pair", device + "serverchallengeresp=" + BeamCrypto.hex(BeamCrypto.aes(proof, aesKey, true)));
            requirePaired(signed);
            byte[] signedSecret = BeamCrypto.unhex(tag(signed, "pairingsecret"));
            if (signedSecret.length <= 16) throw new IOException("Некорректная подпись Beam");
            byte[] serverSecret = Arrays.copyOf(signedSecret, 16);
            Signature verifier = Signature.getInstance(signatureAlgorithm(reported.getPublicKey().getAlgorithm()));
            verifier.initVerify(reported); verifier.update(serverSecret);
            if (!verifier.verify(Arrays.copyOfRange(signedSecret, 16, signedSecret.length))) throw new IOException("Не удалось проверить сервер Beam");
            if (!MessageDigest.isEqual(Arrays.copyOf(response, 32), BeamCrypto.hash(BeamCrypto.concat(challenge, reported.getSignature(), serverSecret)))) throw new BeamErrors.Credentials();
            Signature signer = Signature.getInstance(signatureAlgorithm(crypto.getClientPrivateKey().getAlgorithm()));
            signer.initSign(crypto.getClientPrivateKey()); signer.update(secret);
            requirePaired(xml("pair", device + "clientpairingsecret=" + BeamCrypto.hex(BeamCrypto.concat(secret, signer.sign()))));
            requirePaired(xml("pair", device + "phrase=pairchallenge"));
            return reported;
        } finally {
            firstLoginRequest = false;
            Arrays.fill(password, '\0');
            if (aesKey != null) Arrays.fill(aesKey, (byte) 0);
            if (passwordKey != null) Arrays.fill(passwordKey, (byte) 0);
        }
    }

    private static String signatureAlgorithm(String key) throws IOException {
        if ("RSA".equals(key)) return "SHA256withRSA";
        if ("EC".equals(key)) return "SHA256withECDSA";
        throw new IOException("Неподдерживаемый сертификат Beam");
    }
    private static void requirePaired(String xml) throws Exception { if (!"1".equals(tag(xml, "paired"))) throw new IOException("Вход Beam не завершён"); }

    public String serverInfo() throws Exception { return xml("serverinfo", null); }
    public void viewOnly(boolean view) throws Exception { xml("beam/mode", "view=" + (view ? "1" : "0")); }
    public void switchScreen(int appId) throws Exception { xml("beam/switch", "appid=" + appId); }
    public void logout() throws Exception { xml("beam/logout", null); }
    public byte[] preview(int appId) throws Exception {
        byte[] bytes = request("beam/preview", "appid=" + appId, null, 128 * 1024);
        return bytes.length > 2 && (bytes[0] & 255) == 255 && (bytes[1] & 255) == 216 ? bytes : null;
    }
    public String clipboard() throws Exception { return new String(request("actions/clipboard", "type=text", null, 64 * 1024), StandardCharsets.UTF_8); }
    public void clipboard(String text) throws Exception {
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        if (bytes.length > 64 * 1024) throw new IOException("Текст превышает 64 КБ");
        request("actions/clipboard", "type=text", bytes, 64 * 1024);
    }

    public List<Screen> screens() throws Exception {
        NodeList nodes = document(xml("applist", null)).getElementsByTagName("App");
        List<Screen> screens = new ArrayList<>();
        for (int i=0; i<nodes.getLength(); i++) {
            Element app = (Element) nodes.item(i);
            Screen screen = new Screen();
            screen.id=number(value(app,"ID")); screen.title=value(app,"AppTitle");
            screen.virtual="1".equals(value(app,"BeamVirtual")); screen.primary="1".equals(value(app,"BeamPrimary"));
            screen.width=number(value(app,"BeamWidth")); screen.height=number(value(app,"BeamHeight")); screen.refresh=number(value(app,"BeamRefresh"));
            screen.hdr="1".equals(value(app,"IsHdrSupported")); screen.all="1".equals(value(app,"BeamAll"));
            if (screen.id > 0 && !screen.all) screens.add(screen);
        }
        return screens;
    }
    private static String value(Element element, String name) {
        NodeList nodes=element.getElementsByTagName(name);
        return nodes.getLength()==0 ? "" : nodes.item(0).getTextContent();
    }
    public static final class Screen {
        public int id, width, height, refresh;
        public String title = "Экран";
        public boolean virtual, primary, hdr, all;
        public String description() {
            return virtual ? "Виртуальный экран · по параметрам клиента" : width + " × " + height + " · " + refresh + " Гц" + (primary ? " · основной" : "");
        }
    }
}
