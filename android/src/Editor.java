package dev.sublang.pocket;

import android.app.*;
import android.content.Intent;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.*;
import android.text.*;
import android.text.style.ForegroundColorSpan;
import android.view.*;
import android.view.inputmethod.EditorInfo;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.regex.*;

public final class Editor extends Activity {
    private static final int BG = 0xff10141c, PANEL = 0xff1a212d, INK = 0xffeef3fc;
    private static final int GREEN = 0xff68e5bb, MUTED = 0xffa3b1c6, RED = 0xffff9696;
    private static final int OPEN = 11, SAVE = 12, MAX_SOURCE = 256 * 1024;
    private static final String[] NAMES = {"Hello SUB", "Ask a question", "Fibonacci", "Blank file"};
    private static final String[] EXAMPLES = {
        "# Welcome to SUB Pocket\nlet name = \"Android\"\nprintln(\"Hello, \" + name + \"!\")\n\nfor i in range(1, 6) {\n    println(i, i * i)\n}\n",
        "let name = input(\"Your name? \")\nprintln(\"Hello, \" + name + \"!\")\n",
        "import \"math\"\n\nfor i in range(10) {\n    println(i, fib(i))\n}\n",
        ""
    };
    private static final Pattern TOKENS = Pattern.compile(
        "(#[^\\n]*|//[^\\n]*)|(\"(?:\\\\.|[^\"\\\\\\n])*+\")|\\b(fn|let|const|if|elif|else|while|for|in|return|import|true|false|null|break|continue)\\b|\\b(\\d+)\\b|\\b([a-zA-Z_]\\w*)(?=\\()");
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService files = Executors.newSingleThreadExecutor();
    private final ExecutorService runs = Executors.newSingleThreadExecutor();
    private EditText code, input;
    private TextView status, console, position;
    private ScrollView scroll;
    private Button run, send;
    private RunSession session;
    private final Runnable saveDraft = this::persist;
    private final Runnable highlight = this::colorCode;

    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
    private void panel(View v, int color, int radius) {
        GradientDrawable background = new GradientDrawable();
        background.setCornerRadius(dp(radius));
        background.setColor(color);
        v.setBackground(background);
    }
    private LinearLayout row() {
        LinearLayout l = new LinearLayout(this);
        l.setGravity(Gravity.CENTER_VERTICAL);
        return l;
    }
    private TextView text(String value, int size, int color) {
        TextView v = new TextView(this);
        v.setText(value);
        v.setTextSize(size);
        v.setTextColor(color);
        return v;
    }
    private Button button(String label, View.OnClickListener action) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextSize(14);
        b.setTextColor(INK);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setPadding(dp(10), 0, dp(10), 0);
        b.setOnClickListener(action);
        panel(b, PANEL, 10);
        return b;
    }
    private void add(LinearLayout box, View child, int height, float weight) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(
            box.getOrientation() == LinearLayout.VERTICAL ? -1 : weight > 0 ? 0 : -2, dp(height), weight);
        p.setMargins(dp(3), dp(3), dp(3), dp(3));
        box.addView(child, p);
    }
    private EditText field(String hint) {
        EditText v = new EditText(this);
        v.setTypeface(Typeface.MONOSPACE);
        v.setTextSize(15);
        v.setTextColor(INK);
        v.setHintTextColor(MUTED);
        v.setHint(hint);
        v.setPadding(dp(12), dp(8), dp(12), dp(8));
        v.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS |
                       InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD);
        panel(v, PANEL, 12);
        return v;
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setBackgroundColor(BG);
        page.setOnApplyWindowInsetsListener((v, insets) -> {
            int top = 0, bottom = 0;
            if (Build.VERSION.SDK_INT >= 35) {
                android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars()
                    | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
                top = bars.top;
                bottom = bars.bottom;
                v.setPadding(dp(9) + bars.left, top, dp(9) + bars.right, bottom);
            } else v.setPadding(dp(9), 0, dp(9), 0);
            return insets;
        });
        LinearLayout bar = row();
        TextView brand = text("SUB Pocket", 21, INK);
        brand.setTypeface(Typeface.DEFAULT_BOLD);
        ImageView logo = new ImageView(this);
        logo.setImageDrawable(getApplicationInfo().loadIcon(getPackageManager()));
        bar.addView(logo, dp(35), dp(35));
        brand.setPadding(dp(6), 0, 0, 0);
        add(bar, brand, 38, 1);
        brand.setGravity(Gravity.CENTER_VERTICAL);
        run = button("▶  Run", v -> { if (session == null) startRun(); else stopRun(); });
        run.setTextColor(BG);
        panel(run, GREEN, 12);
        add(bar, run, 42, 0);
        page.addView(bar);
        LinearLayout actions = row();
        add(actions, button("Open", v -> choose(false)), 37, 1);
        add(actions, button("Save as", v -> choose(true)), 37, 1);
        add(actions, button("Examples", v -> examples()), 37, 1);
        page.addView(actions);
        code = field("Write SUB here…");
        code.setInputType(code.getInputType() | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        code.setGravity(Gravity.TOP | Gravity.START);
        code.setTypeface(Typeface.MONOSPACE);
        code.setLineSpacing(dp(3), 1f);
        code.setFilters(new InputFilter[]{new InputFilter.LengthFilter(MAX_SOURCE)});
        add(page, code, 0, 3);
        LinearLayout keys = row();
        for (String token : new String[]{"↹", "()", "{}", "[]", "\"\"", "=", "+"}) {
            Button key = button(token, v -> insert(token));
            key.setPadding(0, 0, 0, 0);
            key.setTypeface(Typeface.MONOSPACE);
            key.setTextColor(0xffa9d3ff);
            if (token.equals("↹")) key.setContentDescription("Indent");
            add(keys, key, 34, 1);
        }
        page.addView(keys);
        LinearLayout caption = row();
        TextView title = text("CONSOLE", 11, MUTED);
        title.setLetterSpacing(0.12f);
        add(caption, title, 20, 0);
        status = text("Ready", 12, GREEN);
        add(caption, status, 20, 1);
        position = text("", 12, MUTED);
        add(caption, position, 20, 0);
        page.addView(caption);
        console = text("Tap Run to start.", 14, INK);
        console.setTypeface(Typeface.MONOSPACE);
        console.setTextIsSelectable(true);
        console.setPadding(dp(12), dp(10), dp(12), dp(10));
        scroll = new ScrollView(this);
        panel(scroll, 0xff090d13, 12);
        scroll.addView(console);
        add(page, scroll, 0, 2);
        LinearLayout stdin = row();
        input = field("Program input");
        input.setSingleLine(true);
        input.setImeOptions(EditorInfo.IME_ACTION_SEND);
        input.setOnEditorActionListener((v, action, event) -> { submit(); return true; });
        add(stdin, input, 44, 1);
        send = button("Send", v -> submit());
        send.setTextColor(GREEN);
        add(stdin, send, 44, 0);
        page.addView(stdin);
        setContentView(page);
        setRunning(false, "Ready");
        code.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {}
            public void afterTextChanged(Editable s) {
                ui.removeCallbacks(highlight);
                ui.removeCallbacks(saveDraft);
                ui.postDelayed(highlight, 120);
                ui.postDelayed(saveDraft, 600);
            }
        });
        code.setText(getSharedPreferences("editor", MODE_PRIVATE).getString("draft", EXAMPLES[0]));
    }

    private void insert(String token) {
        code.requestFocus();
        int start = Math.max(0, Math.min(code.getSelectionStart(), code.getSelectionEnd()));
        int end = Math.max(start, Math.max(code.getSelectionStart(), code.getSelectionEnd()));
        Editable text = code.getText();
        if (token.equals("↹")) token = "    ";
        boolean pair = token.length() == 2;
        String added = pair ? token.charAt(0) + text.subSequence(start, end).toString() + token.charAt(1) : token;
        text.replace(start, end, added);
        code.setSelection(Math.min(text.length(), start + added.length() - (pair ? 1 : 0)));
    }

    private void colorCode() {
        Editable e = code.getText();
        int lines = 1;
        for (int i = 0; i < e.length(); i++) if (e.charAt(i) == '\n') lines++;
        position.setText(lines == 1 ? "1 line" : lines + " lines");
        for (ForegroundColorSpan span : e.getSpans(0, e.length(), ForegroundColorSpan.class))
            e.removeSpan(span);
        if (e.length() > 24000) return;
        Matcher m = TOKENS.matcher(e);
        while (m.find()) {
            int color = m.start(1) >= 0 ? MUTED : m.start(2) >= 0 ? GREEN :
                        m.start(3) >= 0 ? 0xffc7a2ff : m.start(4) >= 0 ? 0xffffcc8b : 0xff8acaff;
            e.setSpan(new ForegroundColorSpan(color), m.start(), m.end(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    private void persist() {
        getSharedPreferences("editor", MODE_PRIVATE).edit().putString("draft", code.getText().toString()).apply();
    }
    private void submit() {
        String line = input.getText().toString();
        if (session != null && session.send(line)) {
            append(line + "\n");
            input.setText("");
        }
    }
    private void append(String value) {
        console.append(value);
        scroll.post(() -> scroll.scrollTo(0, console.getBottom()));
    }
    private void setRunning(boolean running, String label) {
        status.setText(label);
        status.setTextColor(label.startsWith("Exit") || label.equals("Error") ? RED : GREEN);
        run.setText(running ? "■  Stop" : "▶  Run");
        panel(run, running ? RED : GREEN, 12);
        input.setEnabled(running);
        send.setEnabled(running);
        send.setAlpha(running ? 1f : 0.5f);
    }
    private void stopRun() {
        if (session != null) session.stop();
        session = null;
        setRunning(false, "Stopped");
    }
    private void startRun() {
        String source = code.getText().toString();
        if (source.trim().isEmpty()) { toast("Enter a program first"); return; }
        persist();
        console.setText("");
        input.setText("");
        setRunning(true, "Running");
        RunSession job = new RunSession();
        session = job;
        runs.execute(() -> {
            try {
                File dir = getFilesDir();
                File lib = new File(dir, "stdlib");
                if (!lib.isDirectory() && !lib.mkdir()) throw new IOException("Cannot prepare modules");
                for (String name : getAssets().list("stdlib")) {
                    try (InputStream in = getAssets().open("stdlib/" + name)) {
                        Files.copy(in, new File(lib, name).toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                    }
                }
                Files.write(new File(dir, "main.sb").toPath(), source.getBytes(StandardCharsets.UTF_8));
                File binary = new File(getApplicationInfo().nativeLibraryDir, "libsubi.so");
                ProcessBuilder command = new ProcessBuilder(binary.getAbsolutePath(), "main.sb").directory(dir);
                command.environment().put("SUB_PATH", lib.getAbsolutePath());
                command.environment().put("HOME", dir.getAbsolutePath());
                command.environment().put("TMPDIR", getCacheDir().getAbsolutePath());
                job.start(command, new RunSession.Listener() {
                    public void output(String text) {
                        ui.post(() -> { if (session == job) append(text); });
                    }
                    public void finished(String label) {
                        ui.post(() -> { if (session == job) { session = null; setRunning(false, label); } });
                    }
                });
            } catch (IOException | RuntimeException e) {
                ui.post(() -> {
                    if (session != job) return;
                    append(e.toString());
                    session = null;
                    setRunning(false, "Error");
                });
            }
        });
    }
    private void toast(String msg) { Toast.makeText(this, msg, Toast.LENGTH_LONG).show(); }
    private void replace(String source) {
        Runnable apply = () -> { stopRun(); code.setText(source); console.setText(""); setRunning(false, "Ready"); };
        if (code.length() == 0) apply.run();
        else new AlertDialog.Builder(this).setTitle("Replace current draft?")
            .setMessage("Use Save as first to keep a copy.")
            .setPositiveButton("Replace", (d, id) -> apply.run()).setNegativeButton("Cancel", null).show();
    }
    private void examples() {
        new AlertDialog.Builder(this).setTitle("Examples")
            .setItems(NAMES, (d, i) -> replace(EXAMPLES[i])).show();
    }
    private void choose(boolean save) {
        Intent i = new Intent(save ? Intent.ACTION_CREATE_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE).setType(save ? "text/plain" : "*/*");
        if (save) i.putExtra(Intent.EXTRA_TITLE, "main.sb");
        startActivityForResult(i, save ? SAVE : OPEN);
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        String source = code.getText().toString();
        files.execute(() -> {
            try {
                if (request == SAVE) {
                    try (OutputStream out = getContentResolver().openOutputStream(uri, "wt")) {
                        if (out == null) throw new IOException("Cannot write file");
                        out.write(source.getBytes(StandardCharsets.UTF_8));
                    }
                    ui.post(() -> toast("Saved"));
                } else if (request == OPEN) {
                    try (InputStream in = getContentResolver().openInputStream(uri)) {
                        if (in == null) throw new IOException("Cannot open file");
                        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                        byte[] buf = new byte[8192];
                        for (int n; (n = in.read(buf)) != -1;) {
                            if (bytes.size() + n > MAX_SOURCE) throw new IOException("Open files up to 256 KiB");
                            bytes.write(buf, 0, n);
                        }
                        String content = bytes.toString("UTF-8");
                        ui.post(() -> { if (!isDestroyed()) replace(content); });
                    }
                }
            } catch (IOException | SecurityException e) { ui.post(() -> toast(e.getMessage())); }
        });
    }
    @Override protected void onPause() { persist(); super.onPause(); }
    @Override protected void onDestroy() {
        stopRun();
        ui.removeCallbacksAndMessages(null);
        runs.shutdownNow();
        files.shutdown();
        super.onDestroy();
    }
}
