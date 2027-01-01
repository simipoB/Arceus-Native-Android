package com.nxnative;

// Whether the game's textures are converted ahead on this phone (SetupActivity.texPrefillPending): a few minutes and up to 10 GB, so only where the engine reads the
// result. What it does with BC textures on this GPU it says itself: gpu_textures.txt, written at every start by its own rule (vk_quirks.h gpu_bc_word, android_main.c
// dm_tex_note), "native" (the GPU has them), "compact" (converted and kept) or "decode" (PowerVR, the Mali-G615 on Arm's driver before r49: never reads a pack), and for
// which driver, "stock" or "package". Nothing of Android in here: tools/tests/TexPrefillTest.java runs it on a PC
final class TexPrefill {
    static final int NOTHING = 0, CONVERT = 1, REMOVE = 2;   // REMOVE: a pack nothing reads on this phone, its room given back

    // the engine's word, when it is for the kind of driver chosen now; else "": not known (no start yet since the update, or another driver since)
    static String known(String line, boolean pkg) { String[] w = words(line); return w.length > 1 && w[1].equals(pkg ? "package" : "stock") ? w[0] : ""; }

    // gpu: known(); pkg: a driver package chosen; format: the player's Texture format, DM_VK_BC_TRANSCODE ("" Auto, "on" Compact, "off" Full decode); done: the setup's
    // marker, prefill.done ("" none, else "<version> <result>"; "decode": left out because the phone's own driver decodes, "left": although the engine converts, not asked again); snapdragon: Qualcomm made the chip; test: the engine's switches that hide a GPU's BC textures
    static int decide(String gpu, boolean pkg, String format, String done, String version, boolean snapdragon, boolean test) {
        boolean compact = !format.isEmpty() && !format.equals("off"); int unread = pkg ? NOTHING : REMOVE;   // (with a package chosen the pack may be the phone's own driver's: it stays)
        if (gpu.equals("native") && !test) return unread;
        if (format.equals("off")) return NOTHING;   // (Full decode reads none, but the player may switch back: the pack stays)
        if (gpu.equals("decode") && !compact) return unread;
        // A Snapdragon: nearly all have BC textures, but an Adreno 619 / 650 / 660 on an older driver has none. A new setup asks the driver itself and converts there (setup_game.py),
        //   and that pack stays; a game set up before is never given the minutes and gigabytes unasked: the player's Compact does it
        if (snapdragon && !test && !compact) return NOTHING;
        String[] d = words(done); boolean tried = d.length > 0 && d[0].equals(version);
        if (tried && d.length > 1 && d[1].equals("decode")) tried = !compact && !gpu.equals("compact");   // (left out because the engine decoded them: made once it does not)
        return tried ? NOTHING : CONVERT;
    }
    private static String[] words(String s) { s = s == null ? "" : s.trim(); return s.isEmpty() ? new String[0] : s.split("\\s+"); }
}
