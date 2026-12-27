package org.battlepod.mechbay;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.RouteInfo;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.text.InputType;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.webkit.JsResult;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.net.Inet4Address;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import javax.net.SocketFactory;

/**
 * Finds the center's Mech Bay on the Wi-Fi and shows it. The last bay used is tried first; otherwise the whole
 * network is asked, a lone bay opens by itself, and several are listed.
 */
public class MainActivity extends Activity {
    private FrameLayout root;
    private View search;
    private WebView web;
    private Steel.Radar radar;
    private LinearLayout list;
    private TextView info;
    private Button go, address;
    private Typeface face;
    private Finder finder;
    private SharedPreferences kept;
    private Finder.Bay open;
    private boolean offline;
    private boolean ready;          // the page has something to show
    private int above;              // how far down the camera reaches, in pixels
    private ConnectivityManager.NetworkCallback wifi;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        kept = getPreferences(MODE_PRIVATE);
        face = getResources().getFont(R.font.michroma);
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);      // (the search; the page turns as it likes)
        root = new FrameLayout(this);
        search = searchScreen();
        root.addView(search);
        setContentView(root);
        fill();
        look(true);
        wifi = new ConnectivityManager.NetworkCallback() {
            @Override public void onLinkPropertiesChanged(Network n, LinkProperties l) {
                runOnUiThread(() -> joined(n));
            }
        };
        getSystemService(ConnectivityManager.class).registerNetworkCallback(
                new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build(), wifi);
    }

    /** The phone is on a Wi-Fi (again): an open page goes on by it, and a search that had none starts. */
    private void joined(Network n) {
        if (isDestroyed()) return;
        if (open != null && open.net.tag != null) getSystemService(ConnectivityManager.class).bindProcessToNetwork(n);
        else if (open == null && offline) look(true);
    }

    // ------------------------------------------------------------ the search screen
    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private TextView text(String s, float size, int color, boolean heading) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(size);
        t.setTextColor(color);
        if (heading) t.setTypeface(face);
        return t;
    }

    private Button button(String s, float size, android.graphics.drawable.Drawable back, View.OnClickListener press) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTypeface(face);
        b.setTextSize(size);
        b.setTextColor(Color.WHITE);
        b.setShadowLayer(2, dp(1), dp(1), Color.BLACK);
        b.setBackground(back);
        b.setStateListAnimator(null);
        b.setPadding(dp(22), 0, dp(22), 0);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setOnClickListener(press);
        return b;
    }

    private static LinearLayout.LayoutParams row(int w, int h, float weight, int left, int top, int right, int bottom) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, h, weight);
        p.setMargins(left, top, right, bottom);
        return p;
    }

    private View searchScreen() {
        final int fill = ViewGroup.LayoutParams.MATCH_PARENT, wrap = ViewGroup.LayoutParams.WRAP_CONTENT, m = dp(14);
        FrameLayout f = new FrameLayout(this);
        ImageView metal = new ImageView(this);
        metal.setImageResource(R.drawable.metal);
        metal.setScaleType(ImageView.ScaleType.CENTER_CROP);
        f.addView(metal, fill, fill);
        LinearLayout v = new LinearLayout(this);
        v.setOrientation(LinearLayout.VERTICAL);
        f.addView(v, fill, fill);

        FrameLayout top = new FrameLayout(this);
        View strip = new View(this);
        strip.setBackground(Steel.strip(this));
        top.addView(strip, fill, dp(16));
        TextView title = text("Mech Bay", 17, Steel.ORANGE, true);
        title.setGravity(Gravity.CENTER);
        title.setBackgroundColor(Color.BLACK);
        title.setPadding(dp(34), 0, dp(34), 0);
        top.addView(title, new FrameLayout.LayoutParams(wrap, dp(44), Gravity.CENTER_HORIZONTAL));
        v.addView(top, fill, wrap);
        // beside the camera, as the page: the strip reaches up there, the title stays below
        f.setOnApplyWindowInsetsListener((x, i) -> {
            above = Build.VERSION.SDK_INT >= 28 && i.getDisplayCutout() != null ? i.getDisplayCutout().getSafeInsetTop() : 0;
            strip.getLayoutParams().height = dp(16) + above;
            ((FrameLayout.LayoutParams) title.getLayoutParams()).topMargin = above;
            top.requestLayout();
            return i;
        });

        FrameLayout display = new FrameLayout(this);
        display.setBackground(Steel.well(this, false));
        radar = new Steel.Radar(this);
        display.addView(radar, fill, fill);
        v.addView(display, row(fill, 0, 1, m, m, m, 0));

        // All below the radar is as high with a bay found as without, and as the page's sign-in (mechbay.css #signin):
        // the radar is in one place from the search to the garage. The information takes what the bays leave.
        LinearLayout below = new LinearLayout(this);
        below.setOrientation(LinearLayout.VERTICAL);
        below.setMinimumHeight(dp(256));
        v.addView(below, fill, wrap);

        list = new LinearLayout(this);
        list.setOrientation(LinearLayout.VERTICAL);
        ScrollView scroll = new ScrollView(this) {
            @Override protected void onMeasure(int w, int h) {        // (many bays scroll; the radar keeps its room)
                super.onMeasure(w, View.MeasureSpec.makeMeasureSpec(dp(184), View.MeasureSpec.AT_MOST));
            }
        };
        scroll.addView(list);
        below.addView(scroll, row(fill, wrap, 0, m, dp(4), m, 0));

        below.addView(text("Center information", 12, Steel.PALE, false), row(wrap, wrap, 0, m + dp(2), dp(10), m, dp(3)));
        info = text("", 14, Steel.GREEN, false);
        info.setBackground(Steel.well(this, true));
        info.setPadding(dp(12), dp(10), dp(12), dp(10));
        info.setMinLines(2);
        info.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        below.addView(info, row(fill, wrap, 1, m, 0, m, 0));

        LinearLayout keys = new LinearLayout(this);
        keys.setGravity(Gravity.CENTER_VERTICAL);
        address = button("Address", 11, Steel.button(this), x -> askAddress());
        keys.addView(address, row(0, dp(48), 1, 0, 0, dp(10), 0));
        go = button("SEARCH", 17, Steel.go(this), x -> look(false));
        keys.addView(go, row(0, dp(58), 1.35f, 0, 0, 0, 0));
        below.addView(keys, row(fill, wrap, 0, m, m, m, m));
        return f;
    }

    private void say(String s, int color) {
        info.setText(s);
        info.setTextColor(color);
    }

    private void showBays(List<Finder.Bay> bays) {
        list.removeAllViews();
        for (Finder.Bay b : bays) {
            Button k = button(b.host + (b.port == Finder.LAUNCHER ? "  (Firestorm only)" : ""), 12, Steel.button(this), x -> show(b));
            list.addView(k, row(ViewGroup.LayoutParams.MATCH_PARENT, dp(48), 0, 0, dp(8), 0, 0));
        }
    }

    // ------------------------------------------------------------ looking
    /** The networks worth asking: Wi-Fi and cable, or the hotspot this phone makes; never the phone company's. */
    private List<Finder.Net> nets() {
        List<Finder.Net> out = new ArrayList<>();
        ConnectivityManager cm = getSystemService(ConnectivityManager.class);
        for (Network n : cm.getAllNetworks()) {
            NetworkCapabilities c = cm.getNetworkCapabilities(n);
            LinkProperties l = cm.getLinkProperties(n);
            if (c == null || l == null || c.hasTransport(NetworkCapabilities.TRANSPORT_VPN)
                    || !(c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) || c.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)))
                continue;
            int router = 0;
            for (RouteInfo r : l.getRoutes())
                if (r.isDefaultRoute() && r.getGateway() instanceof Inet4Address && !r.getGateway().isAnyLocalAddress())
                    router = Finder.ip((Inet4Address) r.getGateway());
            for (LinkAddress a : l.getLinkAddresses())
                if (a.getAddress() instanceof Inet4Address)
                    out.add(new Finder.Net(Finder.ip((Inet4Address) a.getAddress()), a.getPrefixLength(), router, n.getSocketFactory(), n));
        }
        if (!out.isEmpty()) return out;
        try {
            for (NetworkInterface i : Collections.list(NetworkInterface.getNetworkInterfaces()))
                if (i.isUp() && !i.isLoopback() && i.getName().matches("(wlan|ap|swlan|softap|eth|rndis|usb|bt-pan).*"))
                    for (InterfaceAddress a : i.getInterfaceAddresses())
                        if (a.getAddress() instanceof Inet4Address && a.getAddress().isSiteLocalAddress())
                            out.add(new Finder.Net(Finder.ip((Inet4Address) a.getAddress()), a.getNetworkPrefixLength(), 0,
                                    SocketFactory.getDefault(), null));
        } catch (java.net.SocketException e) {
            // no list of them: nothing to ask
        }
        return out;
    }

    private void busy(boolean on) {
        go.setEnabled(!on);
        address.setEnabled(!on);
        radar.show(on, list.getChildCount());
        if (on) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    /** Search; `last`: try the bay used last time first. */
    private void look(boolean last) {
        if (finder != null) finder.stop();
        final Finder f = finder = new Finder();
        offline = false;
        getSystemService(ConnectivityManager.class).bindProcessToNetwork(null);
        showBays(Collections.emptyList());
        busy(true);
        say("Looking for the Mech Bay...", Steel.GREEN);
        final String[] was = last ? Finder.typed(kept.getString("bay", "")) : null;
        // (a PC with the launcher's bay last time may have the pilots server's by now)
        final int port = was == null || was[1].equals("" + Finder.LAUNCHER) ? 0 : Integer.parseInt(was[1]);
        new Thread(() -> {
            List<Finder.Net> nets = nets();
            if (was != null)
                for (Finder.Net n : nets) {
                    Finder.Bay b = Finder.at(was[0], port, n, 1500);
                    if (b != null) {
                        done(f, Collections.singletonList(b), false);
                        return;
                    }
                }
            List<Finder.Bay> found = new ArrayList<>();
            for (int wait = 500; wait <= 1500 && found.isEmpty() && !nets.isEmpty() && !f.stopped(); wait += 1000) {   // (again, slower: a sleepy Wi-Fi)
                final String pass = wait == 500 ? "Searching " : "Searching again, slower: ";
                found = f.search(nets, wait, (n, all) -> {
                    if (n % 32 == 0) runOnUiThread(() -> {
                        if (f == finder && !f.stopped()) say(pass + where(nets) + "\n" + n * 100 / all + "%", Steel.GREEN);
                    });
                });
            }
            done(f, found, nets.isEmpty());
        }, "search").start();
    }

    private static String where(List<Finder.Net> nets) {
        String t = Finder.text(nets.get(0).own);
        return "the network of " + t + (nets.size() > 1 ? " and " + (nets.size() - 1) + " more" : "");
    }

    private void done(Finder f, List<Finder.Bay> found, boolean noWifi) {
        runOnUiThread(() -> {
            if (f != finder || f.stopped() || isDestroyed()) return;
            f.stop();
            showBays(found);
            busy(false);
            offline = noWifi;
            if (noWifi) say("This phone is not on Wi-Fi.\nJoin the center's Wi-Fi, then press SEARCH.", Steel.RED);
            else if (found.isEmpty())
                say("No Mech Bay found. Is this phone on the center's Wi-Fi, and the console on?\nPress SEARCH to try again, or type its Address.", Steel.AMBER);
            else if (found.size() == 1) show(found.get(0));
            else say(found.size() + " Mech Bays found. Choose one.", Steel.GREEN);
        });
    }

    private void askAddress() {
        EditText e = new EditText(this);
        e.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        e.setHint("192.168.1.20");
        e.setText(kept.getString("bay", ""));
        e.setSelectAllOnFocus(true);
        FrameLayout box = new FrameLayout(this);
        box.setPadding(dp(20), dp(6), dp(20), 0);
        box.addView(e);
        new AlertDialog.Builder(this).setTitle("The Mech Bay's address").setView(box).setNegativeButton("Cancel", null)
                .setPositiveButton("Open", (dialog, which) -> {
                    String[] t = Finder.typed(e.getText().toString());
                    if (t == null) say("That is not an address. It looks like 192.168.1.20", Steel.AMBER);
                    else tryAddress(t[0], Integer.parseInt(t[1]));
                }).show();
    }

    private void tryAddress(String host, int port) {
        final Finder f = finder = new Finder();
        offline = false;
        getSystemService(ConnectivityManager.class).bindProcessToNetwork(null);
        showBays(Collections.emptyList());
        busy(true);
        say("Asking " + host + "...", Steel.GREEN);
        new Thread(() -> {
            List<Finder.Net> nets = nets();
            nets.add(new Finder.Net(0, 32, 0, SocketFactory.getDefault(), null));     // (or however the phone gets there)
            Finder.Bay b = null;
            for (Finder.Net n : nets) if (b == null) b = Finder.at(host, port, n, 3000);
            final Finder.Bay got = b;
            runOnUiThread(() -> {
                if (f != finder || isDestroyed()) return;
                f.stop();
                busy(false);
                if (got != null) show(got);
                else say("No Mech Bay answers at " + host + (port == 0 ? "" : ":" + port) + ".", Steel.AMBER);
            });
        }, "address").start();
    }

    // ------------------------------------------------------------ the bay itself
    /** The whole screen: the phone's bars hidden (a swipe from the edge shows them a moment). */
    @SuppressWarnings("deprecation") private void fill() {
        Window w = getWindow();
        if (Build.VERSION.SDK_INT >= 28) {      // up beside the camera too: the page keeps its own distance
            WindowManager.LayoutParams p = w.getAttributes();
            p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            w.setAttributes(p);
        }
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = w.getDecorView().getWindowInsetsController();
            if (c == null) return;
            c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            c.hide(WindowInsets.Type.systemBars());
        } else w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
    }

    @Override public void onWindowFocusChanged(boolean has) {
        super.onWindowFocusChanged(has);
        if (has) fill();             // a dialog or the keyboard may have brought the bars back
    }

    private void show(Finder.Bay b) {
        // The center's Wi-Fi may have no internet, and the phone then sends everything by mobile data:
        // the page has to go by the network the bay was found on.
        getSystemService(ConnectivityManager.class).bindProcessToNetwork((Network) b.net.tag);
        kept.edit().putString("bay", b.toString()).apply();
        closePage();
        open = b;
        web = new WebView(this);
        web.setBackgroundColor(0xFF0B0E11);
        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setUserAgentString(s.getUserAgentString() + " MechBay/1.2 top=" + Math.round(above / getResources().getDisplayMetrics().density));
        web.setWebViewClient(new Page());
        web.setWebChromeClient(new Asks());
        root.addView(web, ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        web.setAlpha(0);                        // the search stays in sight until the page has something to show
        web.loadUrl(b.url());
        unveil(web, SystemClock.uptimeMillis() + 5000);
    }

    /** Shows the page as soon as its sign-in or garage is there - the radar of one takes the other's place. */
    private void unveil(WebView v, long latest) {
        if (v != web) return;
        v.evaluateJavascript("!!document.querySelector('#signin:not([hidden]), #app:not([hidden])')", yes -> ready |= "true".equals(yes) && v == web);
        if (!ready && SystemClock.uptimeMillis() < latest) {
            v.postDelayed(() -> unveil(v, latest), 60);
            return;
        }
        ready = false;
        v.animate().alpha(1).setDuration(120).withEndAction(() -> {
            if (v != web) return;
            search.setVisibility(View.GONE);
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED);
        });
    }

    private void closePage() {
        ready = false;
        if (web == null) return;
        root.removeView(web);
        web.destroy();
        web = null;
        open = null;
        search.setVisibility(View.VISIBLE);
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
    }

    /** Back to the search screen, the bay still listed there. */
    private void leave(String why, int color) {
        Finder.Bay b = open;
        closePage();
        if (b != null) showBays(Collections.singletonList(b));
        busy(false);
        say(why, color);
    }

    @Override public void onBackPressed() {
        if (web != null && web.canGoBack()) web.goBack();
        else if (web != null) leave("Choose the Mech Bay to open it again, or SEARCH for another.", Steel.GREEN);
        else super.onBackPressed();
    }

    @Override protected void onDestroy() {
        if (finder != null) finder.stop();
        getSystemService(ConnectivityManager.class).unregisterNetworkCallback(wifi);
        closePage();
        super.onDestroy();
    }

    private final class Page extends WebViewClient {
        /** The bay's own pages stay here; any other link goes to the phone's browser. */
        @Override public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
            Uri u = r.getUrl();
            if (open != null && "http".equals(u.getScheme()) && open.host.equalsIgnoreCase(u.getHost()) && u.getPort() == open.port) return false;
            if (r.isForMainFrame() && ("http".equals(u.getScheme()) || "https".equals(u.getScheme())))
                try {
                    startActivity(new Intent(Intent.ACTION_VIEW, u).addCategory(Intent.CATEGORY_BROWSABLE));
                } catch (ActivityNotFoundException e) {
                    // no browser: the link does nothing
                }
            return true;
        }

        @Override public void onReceivedError(WebView v, WebResourceRequest r, WebResourceError e) {
            if (r.isForMainFrame() && v == web) v.post(() -> {
                if (v == web) leave("The Mech Bay stopped answering.\nIs this phone still on the center's Wi-Fi?", Steel.RED);
            });
        }

        @Override public boolean onRenderProcessGone(WebView v, RenderProcessGoneDetail d) {
            if (v == web) leave("The page stopped. Choose the Mech Bay to open it again.", Steel.AMBER);
            return true;
        }
    }

    /** The page's questions ("Empty this slot?"), under the app's name and not the address. */
    private final class Asks extends WebChromeClient {
        private boolean ask(String message, JsResult r, boolean choice) {
            AlertDialog.Builder b = new AlertDialog.Builder(MainActivity.this).setTitle("Mech Bay").setMessage(message)
                    .setPositiveButton("OK", (d, w) -> r.confirm()).setOnCancelListener(d -> r.cancel());
            if (choice) b.setNegativeButton("Cancel", (d, w) -> r.cancel());
            b.show();
            return true;
        }

        @Override public boolean onJsConfirm(WebView v, String url, String message, JsResult r) { return ask(message, r, true); }

        @Override public boolean onJsAlert(WebView v, String url, String message, JsResult r) { return ask(message, r, false); }

        @Override public Bitmap getDefaultVideoPoster() { return Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888); }
    }
}
