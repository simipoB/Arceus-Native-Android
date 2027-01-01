package com.nxnative;
// The app's real OnlineBridge on a desktop JVM, for run_zald.py: ZaldRoom <server> <room code> <name>. Prints its loopback port, then the room's state on each "s"
public final class ZaldRoom {
    public static void main(String[] a) throws Exception {
        OnlineBridge b = OnlineBridge.get(); System.out.println("port " + b.start()); b.join(a[0], a[1], "", a[2], "galar", "1.3.2");
        for (int c; (c = System.in.read()) >= 0; ) if (c == 's') System.out.println(b.state() + " " + b.members().size()); else if (c == 'm') b.say(" Raid \"open\"! \u30ec "); else if (c == 't') { StringBuilder s = new StringBuilder(); for (OnlineBridge.Said m : b.said()) s.append(m.name).append(": ").append(m.text); System.out.println(s); } else if (c == 'q') { OnlineBridge.quit(); System.exit(0); }
        System.exit(0);
    }
}
