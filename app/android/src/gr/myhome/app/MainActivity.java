package gr.myhome.app;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.os.Bundle;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import android.webkit.JavascriptInterface;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLException;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

/**
 * Shows the bundled web interface and does the network calls for it.
 * The router is identified by its pinned certificate, so the password is never
 * sent to another device that happens to use the same IP on a foreign network.
 */
public class MainActivity extends Activity {
    private static final String ORIGIN = "https://app.myhome/";
    private static final String KEY_ALIAS = "myhome-credentials";

    private final ExecutorService network = Executors.newFixedThreadPool(2);
    private final Object pinLock = new Object();
    private SharedPreferences prefs;
    private WebView web;
    private volatile String lastGoodHost;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        prefs = getSharedPreferences("myhome", MODE_PRIVATE);
        web = new WebView(this);
        web.setBackgroundColor(Color.BLACK);
        web.setFitsSystemWindows(true);
        web.getSettings().setJavaScriptEnabled(true);
        web.getSettings().setAllowFileAccess(false);
        web.getSettings().setAllowContentAccess(false);
        web.setWebChromeClient(new WebChromeClient());
        web.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                return true; // the app never navigates anywhere
            }

            @Override
            public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
                return asset(request.getUrl().toString());
            }
        });
        web.addJavascriptInterface(new Bridge(), "Native");
        setContentView(web);
        web.loadUrl(ORIGIN + "index.html");
    }

    @Override
    protected void onDestroy() {
        network.shutdownNow();
        web.destroy();
        super.onDestroy();
    }

    /** Only the three bundled files are served; everything else is refused. */
    private WebResourceResponse asset(String url) {
        String name = url.startsWith(ORIGIN) ? url.substring(ORIGIN.length()) : "";
        String type = name.equals("index.html") ? "text/html"
                : name.equals("app.js") ? "text/javascript"
                : name.equals("style.css") ? "text/css" : null;
        try {
            if (type != null) {
                return new WebResourceResponse(type, "utf-8", getAssets().open(name));
            }
        } catch (IOException ignored) {
            // falls through to the empty answer
        }
        return new WebResourceResponse("text/plain", "utf-8", new ByteArrayInputStream(new byte[0]));
    }

    private class Bridge {
        @JavascriptInterface
        public void post(int id, String body) {
            network.execute(() -> {
                try {
                    reply(id, true, send(body));
                } catch (Exception e) {
                    reply(id, false, String.valueOf(e.getMessage()));
                }
            });
        }

        @JavascriptInterface
        public void hosts(String lan, String vpn) {
            prefs.edit().putString("lan", lan).putString("vpn", vpn).apply();
            lastGoodHost = null;
        }

        @JavascriptInterface
        public String getHosts() {
            try {
                return new JSONObject().put("lan", prefs.getString("lan", ""))
                        .put("vpn", prefs.getString("vpn", "")).toString();
            } catch (Exception e) {
                return "{}";
            }
        }

        @JavascriptInterface
        public void save(String secret) {
            if (secret.isEmpty()) {
                prefs.edit().remove("secret").remove("iv").apply();
                return;
            }
            try {
                Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
                cipher.init(Cipher.ENCRYPT_MODE, key());
                byte[] sealed = cipher.doFinal(secret.getBytes(StandardCharsets.UTF_8));
                prefs.edit()
                        .putString("secret", Base64.encodeToString(sealed, Base64.NO_WRAP))
                        .putString("iv", Base64.encodeToString(cipher.getIV(), Base64.NO_WRAP))
                        .apply();
            } catch (Exception e) {
                prefs.edit().remove("secret").remove("iv").apply();
            }
        }

        @JavascriptInterface
        public String load() {
            String sealed = prefs.getString("secret", null);
            String iv = prefs.getString("iv", null);
            if (sealed == null || iv == null) {
                return "";
            }
            try {
                Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
                cipher.init(Cipher.DECRYPT_MODE, key(),
                        new GCMParameterSpec(128, Base64.decode(iv, Base64.NO_WRAP)));
                return new String(cipher.doFinal(Base64.decode(sealed, Base64.NO_WRAP)), StandardCharsets.UTF_8);
            } catch (Exception e) {
                return "";
            }
        }
    }

    private SecretKey key() throws Exception {
        KeyStore store = KeyStore.getInstance("AndroidKeyStore");
        store.load(null);
        if (!store.containsAlias(KEY_ALIAS)) {
            KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
            generator.init(new KeyGenParameterSpec.Builder(KEY_ALIAS,
                    KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .build());
            generator.generateKey();
        }
        return (SecretKey) store.getKey(KEY_ALIAS, null);
    }

    private void reply(int id, boolean ok, String text) {
        String js = "window.nativeReply(" + id + "," + ok + "," + JSONObject.quote(text) + ")";
        web.post(() -> web.evaluateJavascript(js, null));
    }

    /** Tries the home address and the VPN address, the one that worked last first. */
    private String send(String body) throws Exception {
        String lan = prefs.getString("lan", "192.168.1.1");
        String vpn = prefs.getString("vpn", "10.77.0.1");
        String first = lastGoodHost != null ? lastGoodHost : lan;
        String second = first.equals(lan) ? vpn : lan;
        try {
            return sendTo(first, body);
        } catch (IOException firstError) {
            try {
                return sendTo(second, body);
            } catch (IOException secondError) {
                lastGoodHost = null;
                // a refused certificate matters more than the other address being unreachable
                if (firstError instanceof SSLException) {
                    throw firstError;
                }
                if (secondError instanceof SSLException) {
                    throw secondError;
                }
                throw new IOException("έλεγξε το Wi-Fi ή το VPN (" + secondError.getMessage() + ")");
            }
        }
    }

    private String sendTo(String host, String body) throws Exception {
        // private IPv4 addresses only: the password can never go to an internet host
        if (!host.matches("(10\\.\\d{1,3}|192\\.168|172\\.(1[6-9]|2\\d|3[01]))\\.\\d{1,3}\\.\\d{1,3}")) {
            throw new IOException("μη έγκυρη διεύθυνση " + host);
        }
        SSLContext tls = SSLContext.getInstance("TLS");
        tls.init(null, new TrustManager[] { new Pinned() }, null);
        HttpsURLConnection c = (HttpsURLConnection) new URL("https://" + host + "/ubus").openConnection();
        c.setSSLSocketFactory(tls.getSocketFactory());
        c.setHostnameVerifier((name, session) -> true); // identity is the pinned certificate
        c.setInstanceFollowRedirects(false);
        c.setConnectTimeout(3000);
        c.setReadTimeout(20000);
        c.setRequestMethod("POST");
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/json");
        try {
            try (OutputStream out = c.getOutputStream()) {
                out.write(body.getBytes(StandardCharsets.UTF_8));
            }
            try (InputStream in = c.getInputStream()) {
                ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                byte[] buffer = new byte[8192];
                for (int n; (n = in.read(buffer)) > 0; ) {
                    bytes.write(buffer, 0, n);
                }
                lastGoodHost = host;
                return bytes.toString("UTF-8");
            }
        } finally {
            c.disconnect();
        }
    }

    private class Pinned implements X509TrustManager {
        @Override
        public void checkClientTrusted(X509Certificate[] chain, String type) throws CertificateException {
            throw new CertificateException("not supported");
        }

        @Override
        public void checkServerTrusted(X509Certificate[] chain, String type) throws CertificateException {
            String seen = fingerprint(chain[0]);
            synchronized (pinLock) {
                String pinned = prefs.getString("pin", null);
                if (pinned == null) {
                    if (!askToTrust(seen)) {
                        throw new CertificateException("το πιστοποιητικό δεν εγκρίθηκε");
                    }
                    prefs.edit().putString("pin", seen).commit();
                } else if (!pinned.equals(seen)) {
                    throw new CertificateException("αυτή η συσκευή δεν είναι το router σου");
                }
            }
        }

        @Override
        public X509Certificate[] getAcceptedIssuers() {
            return new X509Certificate[0];
        }
    }

    private static String fingerprint(X509Certificate certificate) throws CertificateException {
        try {
            StringBuilder hex = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(certificate.getEncoded())) {
                if (hex.length() > 0) {
                    hex.append(':');
                }
                hex.append(String.format("%02X", b & 0xff));
            }
            return hex.toString();
        } catch (Exception e) {
            throw new CertificateException(e);
        }
    }

    /** First connection only: the user compares the fingerprint with the one the installer printed. */
    private boolean askToTrust(String fingerprint) {
        CountDownLatch done = new CountDownLatch(1);
        AtomicBoolean accepted = new AtomicBoolean();
        runOnUiThread(() -> new AlertDialog.Builder(this)
                .setTitle("Νέο router")
                .setMessage("Αποτύπωμα πιστοποιητικού:\n\n" + fingerprint
                        + "\n\nΤαιριάζει με αυτό που έδειξε η εγκατάσταση;")
                .setCancelable(false)
                .setPositiveButton("Ναι, εμπιστοσύνη", (d, w) -> { accepted.set(true); done.countDown(); })
                .setNegativeButton("Όχι", (d, w) -> done.countDown())
                .show());
        try {
            done.await();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return accepted.get();
    }
}
