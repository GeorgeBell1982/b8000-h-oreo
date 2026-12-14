package org.b8000.combinedcodec;

import android.app.Instrumentation;
import android.content.Intent;
import android.content.res.AssetFileDescriptor;
import android.media.MediaCodec;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Bundle;
import android.os.SystemClock;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import javax.net.ssl.HttpsURLConnection;

public final class CombinedCodecProbe extends Instrumentation {
    private static final int REQUEST = 1, RESPONSE = 2, CLOSE = 3;
    private static final int CONFIGURE = 5, DECODE = 6, DRAIN = 7;
    private static final int MAX_MESSAGE = 256 * 1024;
    private static final int MAX_FRAMES = 50;
    private static final byte[] EMPTY = new byte[0];
    private final Bundle results = new Bundle();

    @Override public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        start();
    }

    @Override public void onStart() {
        int status = 0;
        PlaybackSurface screen = null;
        try {
            Intent intent = new Intent(getTargetContext(), PlaybackSurface.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            screen = (PlaybackSurface) startActivitySync(intent);
            screen.awaitSurface();
            play(screen);
            status = -1;
        } catch (Exception e) {
            results.putString("failure", e.getClass().getSimpleName() + " " + e.getMessage());
        } finally {
            if (screen != null) screen.finish();
            finish(status, results);
        }
    }

    private static ByteBuffer packet(int bytes) {
        return ByteBuffer.allocate(bytes).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static byte[] readLimited(InputStream input) throws Exception {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] block = new byte[4096];
        for (int count; (count = input.read(block)) != -1;) {
            if (out.size() + count > MAX_MESSAGE) throw new IllegalArgumentException("Oversize response");
            out.write(block, 0, count);
        }
        return out.toByteArray();
    }

    private static byte[] readReply(LocalSocket socket) throws Exception {
        DataInputStream input = new DataInputStream(socket.getInputStream());
        int status = Integer.reverseBytes(input.readInt());
        int size = Integer.reverseBytes(input.readInt());
        if (status != 1 || size < 0 || size > MAX_MESSAGE)
            throw new IllegalStateException("Worker rejected operation");
        byte[] response = new byte[size];
        input.readFully(response);
        return response;
    }

    private static byte[] call(LocalSocket socket, int operation, byte[] data) throws Exception {
        OutputStream out = socket.getOutputStream();
        out.write(packet(8).putInt(operation).putInt(data.length).array());
        out.write(data);
        return readReply(socket);
    }

    private byte[] license(byte[] request) throws Exception {
        HttpsURLConnection connection = (HttpsURLConnection)
                new URL("https://cwip-shaka-proxy.appspot.com/no_auth").openConnection();
        connection.setInstanceFollowRedirects(false);
        connection.setConnectTimeout(7000);
        connection.setReadTimeout(7000);
        connection.setDoOutput(true);
        connection.setRequestMethod("POST");
        connection.setRequestProperty("Content-Type", "application/octet-stream");
        try {
            try (OutputStream out = connection.getOutputStream()) { out.write(request); }
            int status = connection.getResponseCode();
            results.putInt("license_http", status);
            if (status != 200) throw new IllegalStateException("Google sample license denied");
            try (InputStream input = connection.getInputStream()) { return readLimited(input); }
        } finally {
            connection.disconnect();
        }
    }

    private static byte[] parameterSets(MediaFormat format) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        for (String key : Arrays.asList("csd-0", "csd-1")) {
            ByteBuffer source = format.getByteBuffer(key).duplicate();
            byte[] bytes = new byte[source.remaining()];
            source.get(bytes);
            if (bytes.length < 5 || bytes[0] != 0 || bytes[1] != 0 ||
                    bytes[2] != 0 || bytes[3] != 1) {
                throw new IllegalStateException("Expected Annex B parameter sets");
            }
            out.write(bytes, 0, bytes.length);
        }
        return out.toByteArray();
    }

    private static byte[] encodeSample(ByteBuffer sample, int size, long pts, byte[] prefix,
                                       MediaCodec.CryptoInfo crypto) {
        if (crypto.mode != MediaCodec.CRYPTO_MODE_AES_CTR || crypto.numSubSamples < 1 ||
                crypto.numSubSamples > 128 || crypto.key == null || crypto.key.length != 16 ||
                crypto.iv == null || crypto.iv.length != 16 || size <= 0) {
            throw new IllegalArgumentException("Unsupported sample encryption");
        }
        int total = 44 + 8 * crypto.numSubSamples + prefix.length + size;
        if (total > MAX_MESSAGE) throw new IllegalArgumentException("Oversize encrypted frame");
        ByteBuffer out = packet(total);
        out.putLong(pts).put(crypto.key).put(crypto.iv).putInt(crypto.numSubSamples);
        long declared = 0;
        for (int i = 0; i < crypto.numSubSamples; i++) {
            int clear = crypto.numBytesOfClearData == null ? 0 : crypto.numBytesOfClearData[i];
            int encrypted = crypto.numBytesOfEncryptedData[i];
            if (clear < 0 || encrypted < 0) throw new IllegalArgumentException("Invalid subsample");
            declared += (long) clear + encrypted;
            out.putInt(clear + (i == 0 ? prefix.length : 0)).putInt(encrypted);
        }
        if (declared != size) throw new IllegalArgumentException("Subsamples do not cover the frame");
        sample.position(0);
        sample.limit(size);
        out.put(prefix).put(sample);
        return out.array();
    }

    private void play(PlaybackSurface screen) throws Exception {
        MediaExtractor extractor = new MediaExtractor();
        int frames = 0;
        int encryptedFrames = 0;
        long firstUs = -1;
        long lastUs = -1;
        try (LocalSocket socket = new LocalSocket();
             AssetFileDescriptor media = getTargetContext().getAssets().openFd("sample.mp4");
             InputStream pssh = getTargetContext().getAssets().open("sample.pssh")) {
            socket.connect(new LocalSocketAddress("b8000-google-combined-avc-test"));
            socket.setSoTimeout(12000);
            if (socket.getPeerCredentials().getUid() != 29001) throw new SecurityException("Unexpected codec peer");
            readReply(socket);
            byte[] request = call(socket, REQUEST, readLimited(pssh));
            call(socket, RESPONSE, license(request));
            results.putBoolean("license_accepted", true);

            extractor.setDataSource(media.getFileDescriptor(), media.getStartOffset(), media.getLength());
            int track = -1;
            for (int i = 0; i < extractor.getTrackCount(); i++) {
                if ("video/avc".equals(extractor.getTrackFormat(i).getString(MediaFormat.KEY_MIME))) {
                    track = i;
                    break;
                }
            }
            if (track < 0) throw new IllegalStateException("No H.264 sample track");
            MediaFormat format = extractor.getTrackFormat(track);
            byte[] header = parameterSets(format);
            call(socket, CONFIGURE, packet(8).putInt(format.getInteger(MediaFormat.KEY_WIDTH))
                    .putInt(format.getInteger(MediaFormat.KEY_HEIGHT)).array());
            extractor.selectTrack(track);
            extractor.seekTo(12_000_000, MediaExtractor.SEEK_TO_NEXT_SYNC);

            ByteBuffer input = ByteBuffer.allocateDirect(MAX_MESSAGE);
            MediaCodec.CryptoInfo crypto = new MediaCodec.CryptoInfo();
            long start = SystemClock.elapsedRealtime();
            long deadline = start + 14000;
            while (frames < MAX_FRAMES && SystemClock.elapsedRealtime() < deadline) {
                input.clear();
                int size = extractor.readSampleData(input, 0);
                byte[] pixels;
                if (size < 0) {
                    pixels = call(socket, DRAIN, EMPTY);
                    if (pixels.length == 0) break;
                } else {
                    long pts = extractor.getSampleTime();
                    if ((extractor.getSampleFlags() & MediaExtractor.SAMPLE_FLAG_ENCRYPTED) == 0 ||
                            !extractor.getSampleCryptoInfo(crypto)) {
                        throw new IllegalStateException("Expected protected input after seek");
                    }
                    boolean sync = (extractor.getSampleFlags() & MediaExtractor.SAMPLE_FLAG_SYNC) != 0;
                    pixels = call(socket, DECODE, encodeSample(input, size, pts, sync ? header : EMPTY, crypto));
                    encryptedFrames++;
                    extractor.advance();
                }
                if (pixels.length != 0) {
                    long pts = ByteBuffer.wrap(pixels).order(ByteOrder.LITTLE_ENDIAN).getLong();
                    if (firstUs < 0) firstUs = pts;
                    if (pts < firstUs || pts - firstUs > 14_000_000)
                        throw new IllegalStateException("Unexpected decoded timestamp");
                    long delay = start + (pts - firstUs) / 1000 - SystemClock.elapsedRealtime();
                    if (delay > 0) SystemClock.sleep(delay);
                    screen.present(pixels);
                    lastUs = pts;
                    frames++;
                }
            }
            call(socket, CLOSE, EMPTY);
            if (frames < MAX_FRAMES || encryptedFrames < MAX_FRAMES || lastUs - firstUs < 1_900_000)
                throw new IllegalStateException("Too few protected frames reached the surface");
            results.putBoolean("surface_video_pass", true);
        } finally {
            results.putInt("submitted_encrypted_frames", encryptedFrames);
            results.putInt("posted_surface_frames", frames);
            results.putLong("first_pts_us", firstUs);
            results.putLong("last_pts_us", lastUs);
            extractor.release();
        }
    }
}
