package app.aemu.archive;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.NonWritableChannelException;
import java.nio.channels.ReadableByteChannel;
import java.nio.channels.WritableByteChannel;
import java.util.List;

/**
 * Added for AEmulator Plus (low-space imports). The volumes of a split archive (name.7z.001, .002 ...) read as the one file they
 * make up, in place: nothing is copied. Read-only. The volumes stay owned by the caller: closing this channel closes none of them.
 */
public final class VolumeChannel extends FileChannel {
    private final FileChannel[] parts;
    private final long[] starts;
    private final long[] sizes;
    private final long size;
    private long position;

    public VolumeChannel(List<? extends FileChannel> volumes) throws IOException {
        parts = volumes.toArray(new FileChannel[0]);
        starts = new long[parts.length];
        sizes = new long[parts.length];
        long at = 0;
        for (int i = 0; i < parts.length; i++) {
            starts[i] = at;
            sizes[i] = parts[i].size();
            at += sizes[i];
        }
        size = at;
    }

    /** The last volume that starts at or before [pos] (an empty volume loses to the next one that starts at the same place). */
    private int volumeAt(long pos) {
        int lo = 0, hi = parts.length - 1;
        while (lo < hi) {
            int mid = (lo + hi + 1) >>> 1;
            if (starts[mid] <= pos) lo = mid; else hi = mid - 1;
        }
        return lo;
    }

    @Override public int read(ByteBuffer dst, long pos) throws IOException {
        if (pos < 0) throw new IllegalArgumentException("negative position");
        if (!dst.hasRemaining()) return 0;
        if (pos >= size) return -1;
        int total = 0;
        while (dst.hasRemaining() && pos < size) {
            int i = volumeAt(pos);
            long inside = pos - starts[i];
            int can = (int) Math.min(dst.remaining(), sizes[i] - inside);
            if (can <= 0) break;
            int limit = dst.limit();
            dst.limit(dst.position() + can);
            int n;
            try { n = parts[i].read(dst, inside); } finally { dst.limit(limit); }
            if (n <= 0) break;                 // a volume shorter than it said: what there is
            total += n;
            pos += n;
        }
        return total == 0 ? -1 : total;
    }

    @Override public synchronized int read(ByteBuffer dst) throws IOException {
        int n = read(dst, position);
        if (n > 0) position += n;
        return n;
    }

    @Override public long read(ByteBuffer[] dsts, int offset, int length) throws IOException {
        long total = 0;
        for (int i = offset; i < offset + length; i++) {
            if (!dsts[i].hasRemaining()) continue;
            int n = read(dsts[i]);
            if (n < 0) return total == 0 ? -1 : total;
            total += n;
            if (dsts[i].hasRemaining()) break;
        }
        return total;
    }

    @Override public synchronized long position() { return position; }

    @Override public synchronized FileChannel position(long newPosition) {
        if (newPosition < 0) throw new IllegalArgumentException("negative position");
        position = newPosition;
        return this;
    }

    @Override public long size() { return size; }

    @Override public long transferTo(long from, long count, WritableByteChannel target) throws IOException {
        ByteBuffer buf = ByteBuffer.allocate(1 << 16);
        long done = 0;
        while (done < count) {
            buf.clear();
            buf.limit((int) Math.min(buf.capacity(), count - done));
            int n = read(buf, from + done);
            if (n <= 0) break;
            buf.flip();
            while (buf.hasRemaining()) target.write(buf);
            done += n;
        }
        return done;
    }

    @Override public int write(ByteBuffer src) { throw new NonWritableChannelException(); }
    @Override public long write(ByteBuffer[] srcs, int offset, int length) { throw new NonWritableChannelException(); }
    @Override public int write(ByteBuffer src, long pos) { throw new NonWritableChannelException(); }
    @Override public FileChannel truncate(long s) { throw new NonWritableChannelException(); }
    @Override public long transferFrom(ReadableByteChannel src, long pos, long count) { throw new NonWritableChannelException(); }
    @Override public void force(boolean metaData) { }
    @Override public MappedByteBuffer map(MapMode mode, long pos, long len) { throw new UnsupportedOperationException("volumes are not mapped"); }
    @Override public FileLock lock(long pos, long len, boolean shared) { throw new UnsupportedOperationException(); }
    @Override public FileLock tryLock(long pos, long len, boolean shared) { throw new UnsupportedOperationException(); }
    @Override protected void implCloseChannel() { }
}
