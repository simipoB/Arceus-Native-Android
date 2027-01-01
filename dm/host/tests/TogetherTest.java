package com.nxnative;
// Together.java on a desktop JVM (its own folder of mods in the temporary folder): java com.nxnative.TogetherTest
import java.io.File;
import java.nio.file.*;
public final class TogetherTest {
    static int fails; static void is(String what, boolean ok) { System.out.println((ok ? "ok    " : "FAIL  ") + what); if (!ok) fails++; }
    static void put(Path p, String s) throws Exception { Files.createDirectories(p.getParent()); Files.write(p, s.getBytes("UTF-8")); }
    public static void main(String[] a) throws Exception {
        Together t = Together.parse("role\thost\nplayers\t3\t4\nmods\t0000000000000000\nnode\t0\t1\t0000000000000000\tAna\nnode\t1\t0\t-\tBen\nnode\t3\t0\t00000000000000ff\t\u30ec\u30a4\nnear\t1\t4\t1\tCho\nbad\nnode\tx\n");
        is("the session's lines", t.in && t.host && t.players == 3 && t.max == 4 && t.list.size() == 3 && t.list.get(2).name.equals("\u30ec\u30a4") && t.near.size() == 1 && t.near.get(0).online);
        is("other mods: told only when known", !t.otherMods(t.list.get(0)) && !t.otherMods(t.list.get(1)) && t.otherMods(t.list.get(2)));
        is("no session", !Together.parse("").in);
        Path d = Files.createTempDirectory("tg"), m = d.resolve("mods"), c = d.resolve("cheats"); Files.createDirectories(m); Files.createDirectories(c); File mf = m.toFile(), cf = c.toFile();
        is("nothing on", Together.modsValue(mf, cf).equals(Together.NONE));
        put(m.resolve("-Off/romfs/bin/a"), "x"); is("a mod switched off does not count", Together.modsValue(mf, cf).equals(Together.NONE));
        put(m.resolve("One/romfs/bin/a"), "xyz"); String one = Together.modsValue(mf, cf); is("a mod on", !one.equals(Together.NONE));
        Files.move(m.resolve("One"), m.resolve("Renamed")); is("the same mod under another name: the same value", Together.modsValue(mf, cf).equals(one));
        put(c.resolve("toggles.txt"), "[Fast]\nfalse\n\n[Money]\nTRUE\n"); is("a cheat on: another value", !Together.modsValue(mf, cf).equals(one));
        String v = Together.withMods("1.3.2", one); is("behind the version, within the server's 24 characters", v.length() <= 24 && Together.version(v).equals("1.3.2") && Together.sameMods(v, v) && !Together.sameMods(v, "1.3.2") && Together.withMods("1.3.2", Together.NONE).equals("1.3.2"));
        is("a code typed", Together.code(" k7q x2m ").equals("K7QX2M")); is("an invitation pasted", Together.code("Play Pok\u00e9mon Shield with me! Menu, Online, Join with a code: K7QX2M").equals("K7QX2M"));
        is("no code in it", Together.code("hello there my friend").isEmpty() && Together.code("").isEmpty());
        System.out.println(fails == 0 ? "all passed" : fails + " FAILED"); System.exit(fails);
    }
}
