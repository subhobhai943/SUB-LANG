package dev.sublang.pocket;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** One interpreter process per run. Never block the UI on a pipe. */
final class RunSession {
    interface Listener {
        void output(String text);
        void finished(String status);
    }

    private final ExecutorService writer = Executors.newSingleThreadExecutor();
    private volatile Process child;
    private volatile boolean stopped;
    private static final int MAX_CHARS = 65536;

    void start(ProcessBuilder command, Listener listener) throws IOException {
        if (stopped) return;
        Process p = command.redirectErrorStream(true).start();
        child = p;
        if (stopped) p.destroyForcibly();
        int remaining = MAX_CHARS;
        String status;
        try (Reader reader = new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8)) {
            char[] buf = new char[2048];
            while (!stopped) {
                int size = reader.read(buf);
                if (size < 0) break;
                listener.output(new String(buf, 0, Math.min(size, remaining)));
                remaining -= size;
                if (remaining < 0) {
                    p.destroyForcibly();
                    break;
                }
            }
            int code = p.waitFor();
            status = remaining < 0 ? "Output limit" : code == 0 ? "Finished" : "Exit " + code;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            status = "Interrupted";
        } finally {
            child = null;
            writer.shutdownNow();
            p.destroyForcibly();
        }
        listener.finished(stopped ? "Stopped" : status);
    }

    boolean send(String line) {
        Process p = child;
        if (p == null || stopped || !p.isAlive()) return false;
        try {
            writer.execute(() -> {
                try {
                    OutputStream stdin = p.getOutputStream();
                    stdin.write((line + "\n").getBytes(StandardCharsets.UTF_8));
                    stdin.flush();
                } catch (IOException ignored) {
                    // The program may exit before reading another line.
                }
            });
            return true;
        } catch (java.util.concurrent.RejectedExecutionException ended) {
            return false;
        }
    }

    void stop() {
        stopped = true;
        Process p = child;
        if (p != null) p.destroyForcibly();
        writer.shutdownNow();
    }
}
