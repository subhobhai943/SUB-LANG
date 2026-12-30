package dev.sublang.pocket;

import java.io.*;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.*;

public class SessionTest {
    public static void main(String[] args) throws Exception {
        Path script = Files.createTempFile("pocket-", ".sb");
        try {
            check(script, "import \"math\"\nprintln(fib(8))\n", "21\n", "Finished", false);
            check(script, "let s = input(\"Name: \")\nprintln(\"Hi \" + s)\n",
                  "Name: Hi 世界\n", "Finished", false);
            check(script, "let x = input(\"Name: \")\n", "Name: ", "Stopped", true);
            check(script, "while true { println(\"0123456789\") }\n", null, "Output limit", false);
            System.out.println("Session tests passed");
        } finally { Files.deleteIfExists(script); }
    }

    static void check(Path script, String source, String expected, String status, boolean stop) throws Exception {
        Files.write(script, source.getBytes(StandardCharsets.UTF_8));
        RunSession runner = new RunSession();
        StringBuilder log = new StringBuilder();
        ProcessBuilder command = new ProcessBuilder("./subi", script.toString());
        command.environment().put("SUB_PATH", new File("stdlib").getCanonicalPath());
        CompletableFuture<String> end = new CompletableFuture<>();
        Thread thread = new Thread(() -> {
            try {
                runner.start(command, new RunSession.Listener() {
                    public void output(String text) {
                        log.append(text);
                        if (log.toString().equals("Name: ")) {
                            if (stop) runner.stop();
                            else runner.send("世界");
                        }
                    }
                    public void finished(String label) { end.complete(label); }
                });
            } catch (Exception ex) { end.completeExceptionally(ex); }
        });
        thread.start();
        try {
            String result = end.get(10, TimeUnit.SECONDS);
            if (!status.equals(result) || (expected == null ? log.length() != 65536 : !expected.contentEquals(log)))
                throw new AssertionError(status + " expected, got " + result + " " + log.substring(0, Math.min(200,log.length())));
        } finally { runner.stop(); }
    }
}
