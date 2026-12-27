package org.battlepod.mechbay;

import java.io.IOException;
import java.io.InputStream;
import java.net.Inet4Address;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.TreeMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import javax.net.SocketFactory;

/**
 * Looks for Mech Bay servers: asks every address of the phone's own network for /mechbay/, at the pilots
 * server's port (8770: every game's garage) and the launcher's (8765: Firestorm's alone). Plain Java, no
 * Android in it, so it is tested on a PC.
 */
final class Finder {
    static final int PILOTS = 8770, LAUNCHER = 8765;
    private static final String MARK = "<title>Mech Bay</title>";
    private static final int AT_ONCE = 64;

    /** A network the phone is on: its own address there, the prefix, the router (or 0), and how to reach it. */
    static final class Net {
        final int own, prefix, router;
        final SocketFactory via;
        final Object tag;               // (the android.net.Network, for the page to use too)

        Net(int own, int prefix, int router, SocketFactory via, Object tag) {
            this.own = own; this.prefix = prefix; this.router = router; this.via = via; this.tag = tag;
        }
    }

    static final class Bay {
        final String host;
        final int port;
        final Net net;

        Bay(String host, int port, Net net) { this.host = host; this.port = port; this.net = net; }

        String url() { return "http://" + host + ":" + port + "/mechbay/"; }

        @Override public String toString() { return host + ":" + port; }
    }

    interface Listener {
        void progress(int done, int all);
    }

    static int ip(Inet4Address a) {
        byte[] b = a.getAddress();
        return (b[0] & 255) << 24 | (b[1] & 255) << 16 | (b[2] & 255) << 8 | (b[3] & 255);
    }

    static String text(int ip) {
        return (ip >>> 24) + "." + (ip >>> 16 & 255) + "." + (ip >>> 8 & 255) + "." + (ip & 255);
    }

    /** The addresses to ask: the whole network, or of a large one (over 1022) the phone's and the router's 254. */
    static List<Integer> hosts(Net n) {
        Set<Integer> out = new LinkedHashSet<>();
        if (n.router != 0) out.add(n.router);
        if (n.prefix >= 22 && n.prefix <= 30) {
            range(out, n.own, n.prefix);
        } else if (n.prefix < 22) {
            range(out, n.own, 24);
            if (n.router != 0) range(out, n.router, 24);
        }
        out.remove(n.own);
        return new ArrayList<>(out);
    }

    private static void range(Set<Integer> out, int ip, int prefix) {
        int mask = -1 << (32 - prefix), first = ip & mask, last = first | ~mask;
        for (int a = first + 1; a != last; a++) out.add(a);
    }

    /** Whether a Mech Bay answers there. */
    static boolean answers(String host, int port, SocketFactory via, int wait) {
        try (Socket s = via.createSocket()) {
            s.connect(new InetSocketAddress(host, port), wait);
            s.setSoTimeout(2500);
            s.getOutputStream().write(("GET /mechbay/ HTTP/1.0\r\nHost: " + host + ":" + port
                    + "\r\nConnection: close\r\n\r\n").getBytes(StandardCharsets.US_ASCII));
            InputStream in = s.getInputStream();
            byte[] b = new byte[8192];
            int n = 0;
            for (int k; n < b.length && (k = in.read(b, n, b.length - n)) > 0; ) {
                n += k;
                String t = new String(b, 0, n, StandardCharsets.ISO_8859_1);
                if (t.length() > 12 && !t.startsWith(" 200", 8)) return false;
                if (t.contains(MARK)) return true;
            }
        } catch (IOException | RuntimeException e) {
            // nobody there, or not a bay
        }
        return false;
    }

    /** The bay at one address: at the port given, or (0) at either of the two. Null if there is none. */
    static Bay at(String host, int port, Net net, int wait) {
        int[] ports = port != 0 ? new int[] {port} : new int[] {PILOTS, LAUNCHER};
        for (int p : ports) if (answers(host, p, net.via, wait)) return new Bay(host, p, net);
        return null;
    }

    private volatile boolean stopped;

    void stop() { stopped = true; }

    boolean stopped() { return stopped; }

    /** Every bay on these networks, one per PC: where both ports answer, the pilots server's has it all. */
    List<Bay> search(List<Net> nets, int wait, Listener say) {
        List<Object[]> ask = new ArrayList<>();
        for (Net n : nets)
            for (int h : hosts(n)) {
                ask.add(new Object[] {n, h, PILOTS});
                ask.add(new Object[] {n, h, LAUNCHER});
            }
        TreeMap<Long, Bay> found = new TreeMap<>();
        AtomicInteger done = new AtomicInteger();
        ExecutorService pool = Executors.newFixedThreadPool(AT_ONCE);
        for (Object[] a : ask)
            pool.execute(() -> {
                if (stopped) return;
                Net n = (Net) a[0];
                int h = (Integer) a[1], port = (Integer) a[2];
                if (answers(text(h), port, n.via, wait))
                    synchronized (found) {
                        Bay old = found.get(h & 0xffffffffL);
                        if (old == null || port == PILOTS) found.put(h & 0xffffffffL, new Bay(text(h), port, n));
                    }
                say.progress(done.incrementAndGet(), ask.size());
            });
        pool.shutdown();
        try {
            pool.awaitTermination(2, TimeUnit.MINUTES);
        } catch (InterruptedException e) {
            stopped = true;
        }
        synchronized (found) {
            return new ArrayList<>(found.values());
        }
    }

    /** What someone typed - 192.168.1.20, console:8770, a whole link - as {host, port or "0"}, or null. */
    static String[] typed(String s) {
        s = s.trim().replaceFirst("(?i)^http://", "").replaceFirst("[/?#].*$", "");
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("([A-Za-z0-9][A-Za-z0-9.-]*)(?::(\\d{1,5}))?").matcher(s);
        if (!m.matches()) return null;
        int port = m.group(2) == null ? 0 : Integer.parseInt(m.group(2));
        if (port > 65535 || m.group(2) != null && port == 0) return null;
        return new String[] {m.group(1), String.valueOf(port)};
    }
}
