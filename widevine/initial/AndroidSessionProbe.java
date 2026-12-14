package org.b8000.widevineprobe;
import android.app.Instrumentation;
import android.os.Bundle;
import android.media.MediaDrm;
import java.io.ByteArrayOutputStream;
import android.content.res.AssetFileDescriptor;
import android.media.MediaCodec;
import android.media.MediaCrypto;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.util.HashSet;
import java.util.Arrays;
import java.util.Set;
import java.util.UUID;
import javax.net.ssl.HttpsURLConnection;

public final class AndroidSessionProbe extends Instrumentation {
    private final Bundle results = new Bundle();

    @Override public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        start();
    }

    @Override public void onStart() {
        int code = 0;
        try {
            runProbe();
            code = -1;
        } catch (Exception error) {
            result("failure", error.getClass().getSimpleName() + ": " + error.getMessage());
        } finally {
            finish(code, results);
        }
    }

    private void result(String name, Object value) {
        results.putString(name, String.valueOf(value));
    }

    private static byte[] read(InputStream stream, int limit) throws Exception {
        ByteArrayOutputStream result = new ByteArrayOutputStream();
        byte[] block = new byte[4096];
        int count;
        while ((count = stream.read(block)) != -1) {
            if (result.size() + count > limit) throw new IllegalArgumentException("Response too large");
            result.write(block, 0, count);
        }
        return result.toByteArray();
    }

    private void runProbe() throws Exception {
        UUID id = UUID.fromString("edef8ba9-79d6-4ace-a3c8-27dcd51d21ed");
        boolean supported = MediaDrm.isCryptoSchemeSupported(id, "video/mp4");
        result("widevine_mp4", supported);
        if (!supported) return;

        MediaDrm drm = new MediaDrm(id);
        byte[] session = null;
        try {
            session = drm.openSession();
            result("openSession", "passed");
            byte[] pssh;
            try (InputStream input = getTargetContext().getAssets().open("sample.pssh")) {
                pssh = read(input, 4096);
            }
            MediaDrm.KeyRequest request = drm.getKeyRequest(
                    session, pssh, "video/mp4", MediaDrm.KEY_TYPE_STREAMING, null);
            result("key_request_bytes", request.getData().length);
            HttpsURLConnection connection = (HttpsURLConnection)
                new URL("https://cwip-shaka-proxy.appspot.com/no_auth").openConnection();
            try {
                connection.setInstanceFollowRedirects(false);
                connection.setConnectTimeout(7000);
                connection.setReadTimeout(7000);
                connection.setDoOutput(true);
                connection.setRequestMethod("POST");
                connection.setRequestProperty("Content-Type", "application/octet-stream");
                try (OutputStream output = connection.getOutputStream()) {
                    output.write(request.getData());
                }
                int status = connection.getResponseCode();
                result("license_http", status);
                if (status != 200) throw new IllegalStateException("Sample license denied");
                try (InputStream response = connection.getInputStream()) {
                    drm.provideKeyResponse(session, read(response, 256 * 1024));
                    result("license_accepted", true);
                    decodeVideo(id, session);
                }
            } finally {
                connection.disconnect();
            }
        } finally {
            try {
                if (session != null) drm.closeSession(session);
            } finally {
                drm.release();
            }
        }
    }

    private void decodeVideo(UUID id, byte[] session) throws Exception {
        MediaExtractor extractor = new MediaExtractor();
        MediaCodec codec = null;
        MediaCrypto crypto = null;
        boolean started = false;
        int encryptedSamples = 0;
        int frames = 0;
        Set<Long> protectedTimestamps = new HashSet<>();
        try (AssetFileDescriptor asset = getTargetContext().getAssets().openFd("sample.mp4")) {
            extractor.setDataSource(asset.getFileDescriptor(), asset.getStartOffset(), asset.getLength());
            int video = -1;
            for (int track = 0; track < extractor.getTrackCount(); ++track) {
                String mime = extractor.getTrackFormat(track).getString(MediaFormat.KEY_MIME);
                if (mime != null && mime.startsWith("video/")) {
                    video = track;
                    break;
                }
            }
            if (video == -1) throw new IllegalStateException("Missing video track");
            MediaFormat format = extractor.getTrackFormat(video);
            extractor.selectTrack(video);
            // The public sample starts with eight seconds of clear lead.
            extractor.seekTo(12_000_000, MediaExtractor.SEEK_TO_NEXT_SYNC);
            crypto = new MediaCrypto(id, session);
            codec = MediaCodec.createByCodecName("OMX.google.h264.decoder");
            codec.configure(format, null, crypto, 0);
            codec.start();
            started = true;

            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            MediaCodec.CryptoInfo sampleCrypto = new MediaCodec.CryptoInfo();
            boolean inputEnded = false;
            long deadline = SystemClock.elapsedRealtime() + 12000;
            while (frames < 48 && SystemClock.elapsedRealtime() < deadline) {
                if (!inputEnded) {
                    int index = codec.dequeueInputBuffer(5000);
                    if (index >= 0) {
                        ByteBuffer input = codec.getInputBuffer(index);
                        if (input == null) throw new IllegalStateException("Missing input buffer");
                        int size = extractor.readSampleData(input, 0);
                        if (size < 0) {
                            codec.queueInputBuffer(index, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                            inputEnded = true;
                        } else {
                            long time = extractor.getSampleTime();
                            if (extractor.getSampleCryptoInfo(sampleCrypto)) {
                                if (encryptedSamples == 0) {
                                    byte[] known = new byte[] {(byte)0x80, 0x0a, (byte)0xac, (byte)0xaa,
                                            0x52, 0x29, 0x58, (byte)0xae, (byte)0x88, (byte)0x80,
                                            0x62, (byte)0xb5, 0x69, 0x5d, (byte)0xb6, (byte)0xbf};
                                    result("first_kid_is_track_default", Arrays.equals(known, sampleCrypto.key));
                                    result("first_kid_is_zero", Arrays.equals(new byte[16], sampleCrypto.key));
                                    result("first_encrypted_pts_us", time);
                                }
                                codec.queueSecureInputBuffer(index, 0, sampleCrypto, time, 0);
                                protectedTimestamps.add(time);
                                ++encryptedSamples;
                            } else {
                                codec.queueInputBuffer(index, 0, size, time, 0);
                            }
                            extractor.advance();
                        }
                    }
                }
                int output = codec.dequeueOutputBuffer(info, 5000);
                if (output >= 0) {
                    if (info.size > 0 && protectedTimestamps.remove(info.presentationTimeUs)) ++frames;
                    codec.releaseOutputBuffer(output, false);
                    if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
                }
            }
            if (frames < 48 || encryptedSamples < 48)
                throw new IllegalStateException("Too few encrypted samples or decoded frames");
        } finally {
            result("encrypted_samples_queued", encryptedSamples);
            result("decoded_encrypted_frames", frames);
            try {
                if (codec != null) {
                    try {
                        if (started) codec.stop();
                    } finally {
                        codec.release();
                    }
                }
            } finally {
                if (crypto != null) crypto.release();
                extractor.release();
            }
        }
    }

}
