// Play together (the menu's Online page): what the page needs to know, without Android (dm/host/tests/TogetherTest.java runs it on a desktop JVM). The idea of the page
// (one place to host, join, see who is there and why someone cannot play along) follows Peanuts Native's Peanuts Local; the code is our own.
package com.nxnative;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class Together {
    static final String NONE = "0000000000000000";
    static final class Player { int node; boolean us; String mods, name; }   // mods null: not known (an older version of the app, or a member as another member sees it)
    static final class Near { int players, max; boolean online; String name; }
    boolean host, in; int players, max; String mods = NONE; final List<Player> list = new ArrayList<>(); final List<Near> near = new ArrayList<>();

    // the engine's lines (hle_zald.c dm_ldn_room)
    static Together parse(String s) {
        Together r = new Together();
        for (String l : s.split("\n")) { String[] f = l.split("\t", -1);
            try {
                if (f[0].equals("role") && f.length > 1) { r.in = true; r.host = f[1].equals("host"); }
                else if (f[0].equals("players") && f.length > 2) { r.players = Integer.parseInt(f[1]); r.max = Integer.parseInt(f[2]); }
                else if (f[0].equals("mods") && f.length > 1) r.mods = f[1];
                else if (f[0].equals("node") && f.length > 4) { Player p = new Player(); p.node = Integer.parseInt(f[1]); p.us = f[2].equals("1"); p.mods = f[3].equals("-") ? null : f[3]; p.name = f[4].trim(); r.list.add(p); }
                else if (f[0].equals("near") && f.length > 4) { Near n = new Near(); n.players = Integer.parseInt(f[1]); n.max = Integer.parseInt(f[2]); n.online = f[3].equals("1"); n.name = f[4].trim(); r.near.add(n); }
            } catch (NumberFormatException e) { } }
        return r;
    }
    boolean otherMods(Player p) { return !p.us && p.mods != null && !p.mods.equals(mods); }

    // This start's mods and cheats as one value: the same mods on two phones give the same one. Every file of the mods switched on by its path in the mod and its size (not its
    //   content: an HD pack is gigabytes), the code patches, and the names of the cheats switched on; FNV-1a 64 of the sorted lines. NONE: nothing on
    static String modsValue(File mods, File cheats) { return value(mods(mods), cheats); }
    static List<String> mods(File mods) {
        List<String> l = new ArrayList<>(); File[] ms = mods.listFiles();
        if (ms != null) for (File m : ms) { String n = m.getName(); if (n.startsWith("-") || n.startsWith(".")) continue;
            if (m.isDirectory()) walk(m, "", l); else if (n.toLowerCase(Locale.ROOT).endsWith(".pchtxt")) l.add("p\t" + n + "\t" + m.length()); }
        return l;
    }
    static String value(List<String> mods, File cheats) {
        List<String> l = new ArrayList<>(mods); File t = new File(cheats, "toggles.txt"); String name = null;
        if (t.isFile()) try { for (String s : new String(Files.readAllBytes(t.toPath()), StandardCharsets.UTF_8).split("\n")) { s = s.trim();
            if (s.startsWith("[") && s.endsWith("]")) name = s; else if (name != null && (s.equalsIgnoreCase("true") || s.equals("1"))) l.add("k\t" + name); } } catch (IOException e) { }
        if (l.isEmpty()) return NONE;
        Collections.sort(l); long h = 0xcbf29ce484222325L;
        for (String s : l) for (byte b : (s + "\n").getBytes(StandardCharsets.UTF_8)) { h ^= b & 0xff; h *= 0x100000001b3L; }
        return String.format(Locale.ROOT, "%016x", h);
    }
    private static void walk(File d, String at, List<String> l) {
        File[] k = d.listFiles(); if (k == null) return; Arrays.sort(k);
        for (File f : k) if (f.isDirectory()) walk(f, at + f.getName() + "/", l); else l.add("r\t" + at + f.getName() + "\t" + f.length());
    }

    // In an online room the mods travel behind the game's version ("1.3.2+m1a2b3c4d"; no mods: the version alone), which every room server already passes on
    static String withMods(String version, String mods) { return mods == null || mods.equals(NONE) ? version : version + "+m" + mods.substring(8); }
    static String version(String v) { int i = v.indexOf("+m"); return i < 0 ? v : v.substring(0, i); }
    static boolean sameMods(String a, String b) { int i = a.indexOf("+m"), j = b.indexOf("+m"); return (i < 0 ? "" : a.substring(i)).equals(j < 0 ? "" : b.substring(j)); }

    // a room code out of whatever was pasted: the code alone, or the invitation it came in ("... code K7QX2M ..."); "" when there is none
    static String code(String s) {
        String u = s.trim().toUpperCase(Locale.ROOT); if (u.replaceAll("\\s+", "").matches("[A-Z0-9]{4,12}") && !u.matches(".*\\s\\S{4,}\\s.*")) return u.replaceAll("\\s+", "");
        Matcher m = Pattern.compile("(?<![A-Z0-9])(?=[A-Z0-9]*[A-Z])[A-HJ-NP-Z2-9]{6}(?![A-Z0-9])").matcher(s.trim()); String hit = "";
        while (m.find()) hit = m.group(); return hit;   // (as made by the server: six characters in capitals, no 0 / O, 1 / I; the last one, as the invitation ends with it)
    }
}
