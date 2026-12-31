package app.aemu.archive;

import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.util.List;

/**
 * Added for AEmulator Plus (low-space imports). Reads the entries of a forward-only {@link SevenZReader} (7z, rar) one at a time,
 * straight from the archive, with nothing written to disk: the compact twin of unpacking the whole archive into a temp folder first.
 *
 * <p>{@link #open} hands out a stream of one entry. Asking for entries in increasing order costs one pass over the archive; asking
 * for an earlier one (or the same one again) reopens the archive and decodes from its start, which is slow for a solid archive but
 * needs no space. Only one entry stream is valid at a time: opening the next one ends the previous one.
 */
public final class LazyArchive implements Closeable {
    /** Opens the archive again, positioned before its first entry. */
    public interface Opener { SevenZReader open() throws IOException; }
    public interface Cancel { boolean isCancelled(); }

    private final Opener opener;
    private final Cancel cancel;
    private SevenZReader z;
    private int pos = -1;
    private long generation;
    private int reopened;
    private boolean closed;

    /** [first] is an already open reader that has not been advanced; this object closes it. */
    public LazyArchive(SevenZReader first, Opener opener, Cancel cancel) {
        this.z = first;
        this.opener = opener;
        this.cancel = cancel;
    }

    /** How often the archive had to be decoded again from its start (0 for a plain forward pass). */
    public synchronized int reopenCount() { return reopened; }

    /** The entries of the archive, as the reader lists them: the ordinal of an entry is its index in this list. */
    public synchronized List<SevenZReader.Entry> entries() throws IOException {
        if (closed) throw new IOException("Stream closed");
        if (z == null) { z = opener.open(); pos = -1; }
        return z.entries();
    }

    /** The bytes of entry [ordinal] (its index in {@link #entries}). Closing the stream does not close the archive. */
    public synchronized InputStream open(int ordinal) throws IOException {
        if (closed) throw new IOException("Stream closed");
        if (ordinal < 0) throw new IllegalArgumentException("ordinal " + ordinal);
        try {
            if (z == null || ordinal <= pos) {
                if (z != null) { reopened++; closeQuietly(z); }
                z = null;
                z = opener.open();
                pos = -1;
            }
            while (pos < ordinal) {
                if (cancel != null && cancel.isCancelled()) throw new IOException("cancelled");
                if (z.nextEntry() == null) throw new IOException("archive changed while it was read");
                pos++;
            }
        } catch (IOException | RuntimeException e) {
            // the reader is in an unknown place: the next request starts over
            closeQuietly(z);
            z = null;
            pos = -1;
            throw e;
        }
        final long gen = ++generation;
        return new InputStream() {
            @Override public int read() throws IOException {
                byte[] one = new byte[1];
                return read(one, 0, 1) < 0 ? -1 : one[0] & 0xff;
            }
            @Override public int read(byte[] b, int off, int len) throws IOException {
                if (len == 0) return 0;
                synchronized (LazyArchive.this) {
                    if (closed || gen != generation || z == null) throw new IOException("entry stream is no longer valid");
                    if (cancel != null && cancel.isCancelled()) throw new IOException("cancelled");
                    return z.read(b, off, len);
                }
            }
        };
    }

    @Override public synchronized void close() throws IOException {
        if (closed) return;
        closed = true;
        SevenZReader r = z;
        z = null;
        if (r != null) r.close();
    }

    private static void closeQuietly(Closeable c) {
        if (c == null) return;
        try { c.close(); } catch (IOException | RuntimeException ignored) { }
    }

    /** [r] whose close() also closes [extra] (the channel it reads from). */
    public static SevenZReader closing(final SevenZReader r, final Closeable extra) {
        return new SevenZReader() {
            @Override public List<Entry> entries() { return r.entries(); }
            @Override public Entry nextEntry() throws IOException { return r.nextEntry(); }
            @Override public int read(byte[] b, int off, int len) throws IOException { return r.read(b, off, len); }
            @Override public void close() throws IOException {
                try { r.close(); } finally { if (extra != null) extra.close(); }
            }
        };
    }
}
