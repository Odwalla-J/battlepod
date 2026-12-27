package org.battlepod.mechbay;

import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import javax.net.SocketFactory;

/**
 * The search, on a PC, against stand-in servers on this PC only:
 *   javac -d build/work/test src/org/battlepod/mechbay/Finder.java test/FinderTest.java
 *   java -cp build/work/test org.battlepod.mechbay.FinderTest [own address on a real network, to search it too]
 */
public class FinderTest {
    static int ip(String s) throws Exception { return Finder.ip((Inet4Address) InetAddress.getByName(s)); }

    static Finder.Net net(String own, int prefix, String router) throws Exception {
        return new Finder.Net(ip(own), prefix, router == null ? 0 : ip(router), SocketFactory.getDefault(), null);
    }

    static void is(Object want, Object got) {
        if (!String.valueOf(want).equals(String.valueOf(got))) throw new AssertionError("wanted " + want + ", got " + got);
    }

    static void serve(String host, int port, String answer) throws Exception {
        ServerSocket s = new ServerSocket(port, 50, InetAddress.getByName(host));
        Thread t = new Thread(() -> {
            while (true) try (Socket c = s.accept()) {
                c.getInputStream().read(new byte[2048]);
                c.getOutputStream().write(answer.getBytes("UTF-8"));
            } catch (Exception e) { /* the next one */ }
        });
        t.setDaemon(true);
        t.start();
    }

    public static void main(String[] a) throws Exception {
        List<Integer> h = Finder.hosts(net("192.168.1.132", 24, "192.168.1.1"));
        is(253, h.size());
        is("192.168.1.1", Finder.text(h.get(0)));                       // the router first, never the phone itself
        is(false, h.contains(ip("192.168.1.132")));
        is(false, h.contains(ip("192.168.1.0")) || h.contains(ip("192.168.1.255")));
        is(1021, Finder.hosts(net("10.0.5.9", 22, "10.0.4.1")).size());
        is(507, Finder.hosts(net("10.1.2.3", 8, "10.0.0.1")).size());   // a huge network: the phone's 254 and the router's
        is(0, Finder.hosts(net("10.1.2.3", 32, null)).size());
        is(true, Finder.hosts(net("223.255.255.200", 24, null)).contains(ip("223.255.255.254")));

        is("192.168.1.20 0", String.join(" ", Finder.typed(" 192.168.1.20 ")));
        is("192.168.1.20 8770", String.join(" ", Finder.typed("http://192.168.1.20:8770/mechbay/#slot=1")));
        is("tt-console 0", String.join(" ", Finder.typed("tt-console")));
        for (String bad : new String[] {"", "a b", "1.2.3.4:99999", "1.2.3.4:0", "javascript:x", "https://x", "-x"}) is(null, Finder.typed(bad));

        String page = "HTTP/1.1 200 OK\r\n\r\n<!doctype html><title>Mech Bay</title>";
        serve("127.0.0.2", 8770, page);                                 // a console with both bays
        serve("127.0.0.2", 8765, page);
        serve("127.0.0.3", 8765, page);                                 // a launcher's alone
        serve("127.0.0.4", 8770, "HTTP/1.1 200 OK\r\n\r\n<title>A printer</title>");
        serve("127.0.0.5", 8770, "HTTP/1.1 404 Not Found\r\n\r\n<title>Mech Bay</title>");
        serve("127.0.0.6", 8770, "");
        AtomicInteger most = new AtomicInteger();
        List<Finder.Bay> found = new Finder().search(List.of(net("127.0.0.1", 28, null)), 300, (n, all) -> most.accumulateAndGet(n * 100 / all, Math::max));
        is("[127.0.0.2:8770, 127.0.0.3:8765]", found);
        is(100, most);
        is("http://127.0.0.2:8770/mechbay/", found.get(0).url());
        is("127.0.0.3:8765", Finder.at("127.0.0.3", 0, net("127.0.0.1", 28, null), 300));
        is(null, Finder.at("127.0.0.3", 8770, net("127.0.0.1", 28, null), 300));
        System.out.println("all well");
        if (a.length > 0) {
            long t = System.currentTimeMillis();
            System.out.println("on " + a[0] + "'s network: " + new Finder().search(List.of(net(a[0], 24, null)), 500, (n, all) -> {})
                    + " in " + (System.currentTimeMillis() - t) + " ms");
        }
    }
}
