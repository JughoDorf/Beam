package com.limelight.beam;

import com.limelight.R;
import java.io.IOException;
import java.net.ConnectException;
import java.net.NoRouteToHostException;
import java.net.SocketTimeoutException;
import java.net.UnknownHostException;
import java.security.cert.CertificateException;
import javax.net.ssl.SSLException;

/** Fixed, translated explanations; never display raw URLs, TLS pointers or server payloads. */
public final class BeamErrors {
    private BeamErrors() {}
    public static final class Protocol extends IOException {
        public Protocol() { super("Unsupported network feedback protocol"); }
    }
    public static final class Status extends IOException {
        public final int code;
        public Status(int code) { super("Beam status " + code); this.code = code; }
    }
    public static final class Credentials extends IOException {
        public Credentials() { super("Неверное имя пользователя или пароль"); }
    }
    public static int message(Throwable error) {
        for (Throwable cause = error; cause != null; cause = cause.getCause()) {
            if (cause instanceof CertificateException) return R.string.beam_error_certificate;
        }
        for (Throwable cause = error; cause != null; cause = cause.getCause()) {
            if (cause instanceof Credentials) return R.string.beam_error_credentials;
            if (cause instanceof Status) {
                int code = ((Status) cause).code;
                if (code == 401) return R.string.beam_error_sign_in;
                if (code == 403) return R.string.beam_error_permission;
                if (code == 429) return R.string.beam_error_busy;
            }
            if (cause instanceof SocketTimeoutException) return R.string.beam_error_timeout;
            if (cause instanceof UnknownHostException) return R.string.beam_error_address;
            if (cause instanceof ConnectException || cause instanceof NoRouteToHostException) return R.string.beam_error_network;
            if (cause instanceof SSLException) return R.string.beam_error_tls;
        }
        return R.string.beam_request_failed;
    }
    public static String code(Throwable error) {
        if (error instanceof Status) return "HTTP/Beam " + ((Status) error).code;
        return error.getClass().getSimpleName();
    }
}
