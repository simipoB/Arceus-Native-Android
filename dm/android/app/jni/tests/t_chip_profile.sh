#!/bin/bash
# t_chip_profile.c, and the engine's chip families (chip_profile.h) against the app's copy of the rules (GameSettings.java profile), over every chip number. Needs a JDK (JAVA_HOME or java on the path)
set -eo pipefail; cd "$(dirname "$0")"; T=$(mktemp -d); trap 'rm -r "$T"' EXIT; J=${JAVA_HOME:+$JAVA_HOME/bin/}; G=../../java/com/nxnative/GameSettings.java
${CC:-gcc} -O1 -w -fsanitize=address,undefined t_chip_profile.c -o "$T/t"; R=0; "$T/t" > "$T/out" || R=1; grep -v "✓" "$T/out"
{ echo 'final class T {'; grep 'private static int lead(' $G; echo 'static String of(String mk, String m) { String n; m = m.toLowerCase(java.util.Locale.ROOT);'
  awk '/m = m\.toLowerCase\(java\.util\.Locale\.ROOT\); String n;/ { on = 1; next } on { print } on && /else n = "none";/ { exit }' $G   # (the rules, as they stand in the app)
  cat <<'E'
return n; }
public static void main(String[] a) throws Exception {
    java.io.BufferedReader r = new java.io.BufferedReader(new java.io.InputStreamReader(System.in, "UTF-8")); String l; int n = 0, bad = 0;
    while ((l = r.readLine()) != null) { int b = l.indexOf('|'), e = l.lastIndexOf(' '); String j = of(l.substring(0, b), l.substring(b + 1, e)); n++; if (!j.equals(l.substring(e + 1)) && bad++ < 10) System.out.println("engine: " + l + "; app: " + j); }
    System.out.println("t_chip_profile: " + n + " chips, " + bad + " differ between the engine and the app"); System.exit(bad == 0 && n > 70000 ? 0 : 1); } }
E
} > "$T/T.java"; "${J}javac" -d "$T" "$T/T.java"; "$T/t" list | "${J}java" -cp "$T" T; exit $R
