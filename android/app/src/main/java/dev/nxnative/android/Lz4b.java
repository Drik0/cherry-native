package dev.nxnative.android;

import java.io.IOException;

/**
 * A .nup file of codec 2 (written by other NUP packers): an "LZ4B" container of LZ4 blocks. Layout: "LZ4B", u32 log2 of the block size (16: 64 KiB), u64 the
 * block count n, then n + 1 u64 offsets from the container's start (the last one is its end). Block k holds min(block size, file size - k * block size) bytes;
 * a block stored at exactly that length is raw, any other one is an LZ4 block (no frame). Checked against real files: their content matches the TOC's SHA-256.
 */
final class Lz4b {
    private Lz4b() {}

    interface Sink { void accept(byte[] b, int off, int len) throws IOException; }

    /** Decodes the container z[off, off+n) of a file of size bytes into sink, stopping once max bytes are out (max &lt; 0: all). Returns the bytes given out */
    static long decodeTo(byte[] z, int off, int n, long size, long max, Sink sink) throws IOException {
        if (n < 16 || z[off] != 'L' || z[off + 1] != 'Z' || z[off + 2] != '4' || z[off + 3] != 'B') throw new IOException("not an LZ4B container");
        int lg = (int) le(z, off + 4, 4);
        long nb = le(z, off + 8, 8);
        if (lg < 10 || lg > 24 || nb < 0 || 16 + 8 * (nb + 1) > n) throw new IOException("a bad LZ4B header");
        long bs = 1L << lg;
        if (nb != (size + bs - 1) / bs) throw new IOException("an LZ4B container of " + nb + " blocks for " + size + " bytes");
        byte[] out = new byte[(int) Math.min(bs, Math.max(size, 1))];
        long done = 0;
        for (long k = 0; k < nb; k++) {
            long a = le(z, off + 16 + 8 * (int) k, 8), e = le(z, off + 24 + 8 * (int) k, 8);
            if (a < 16 + 8 * (nb + 1) || e < a || e > n) throw new IOException("an LZ4B block outside its container");
            int want = (int) Math.min(bs, size - done);
            int got = (e - a == want) ? copy(z, off + (int) a, want, out) : block(z, off + (int) a, (int) (e - a), out, want);
            if (got != want) throw new IOException("an LZ4B block decoded to " + got + " bytes, not " + want);
            int give = max < 0 ? want : (int) Math.min(want, max - done);
            sink.accept(out, 0, give);
            done += give;
            if (max >= 0 && done >= max) break;
        }
        return done;
    }

    /** The whole file (max &lt; 0) or at least its first max bytes */
    static byte[] decode(byte[] z, int off, int n, long size, long max) throws IOException {
        long cap = max < 0 ? size : Math.min(size, max);
        if (cap > Integer.MAX_VALUE - 16) throw new IOException("too large to decode into memory");
        byte[] out = new byte[(int) cap];
        int[] at = {0};
        decodeTo(z, off, n, size, cap, (b, o, l) -> { System.arraycopy(b, o, out, at[0], l); at[0] += l; });
        return at[0] == out.length ? out : java.util.Arrays.copyOf(out, at[0]);
    }

    private static int copy(byte[] z, int a, int n, byte[] out) { System.arraycopy(z, a, out, 0, n); return n; }

    /** One LZ4 block (sequences of literals and matches) into out[0, cap) */
    static int block(byte[] z, int p, int n, byte[] out, int cap) throws IOException {
        int end = p + n, o = 0;
        while (p < end) {
            int t = z[p++] & 0xff;
            int lit = t >>> 4;
            if (lit == 15) { int b; do { if (p >= end) throw new IOException("an LZ4 block cut off"); b = z[p++] & 0xff; lit += b; } while (b == 255); }
            if (lit > end - p || lit > cap - o) throw new IOException("an LZ4 literal run past its end");
            System.arraycopy(z, p, out, o, lit); p += lit; o += lit;
            if (p >= end) break;   // the last sequence has literals only
            if (end - p < 2) throw new IOException("an LZ4 block cut off");
            int dist = (z[p] & 0xff) | (z[p + 1] & 0xff) << 8; p += 2;
            if (dist == 0 || dist > o) throw new IOException("an LZ4 match before the block's start");
            int ml = (t & 15) + 4;
            if ((t & 15) == 15) { int b; do { if (p >= end) throw new IOException("an LZ4 block cut off"); b = z[p++] & 0xff; ml += b; } while (b == 255); }
            if (ml > cap - o) throw new IOException("an LZ4 match past the block's end");
            for (int i = 0; i < ml; i++, o++) out[o] = out[o - dist];   // (overlapping copies repeat, byte by byte)
        }
        return o;
    }

    private static long le(byte[] b, int at, int n) { long v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | (b[at + i] & 0xff); return v; }
}
