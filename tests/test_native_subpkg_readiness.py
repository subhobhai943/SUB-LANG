#!/usr/bin/env python3
"""Deep verification of native compiler features required for subpkg & stdlib."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SUBC = os.path.join(ROOT, "subc")
SUBI = os.path.join(ROOT, "subi")


def compile_native(sb_path, out_path, target=None):
    cmd = [SUBC, sb_path, "--native"]
    if target:
        cmd += ["--target", target]
    cmd += ["-o", out_path]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError(
            f"subc failed for {sb_path} (target={target}):\n{r.stdout}\n{r.stderr}"
        )


def run_bin(cmd, stdin_text=None, env=None, cwd=None):
    return subprocess.run(
        cmd,
        input=stdin_text,
        capture_output=True,
        text=True,
        env=env,
        cwd=cwd or ROOT,
        timeout=20,
    )


def test_parity_suites():
    for rel in [
        "tests/test_system_builtins.sb",
        "tests/test_package_stdlib.sb",
        "tests/test_stdlib_extended.sb",
    ]:
        sb = os.path.join(ROOT, rel)
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "prog")
            compile_native(sb, exe)
            # Execute in clean dir with PATH=/nonexistent? Note exec tests in test_system_builtins need /bin/sh or PATH
            r_nat = run_bin([exe], cwd=d)
            r_subi = run_bin([SUBI, sb], cwd=d)
            assert r_nat.returncode == 0, f"{rel} native rc={r_nat.returncode}: {r_nat.stderr}"
            assert r_subi.returncode == 0, f"{rel} subi rc={r_subi.returncode}: {r_subi.stderr}"
            assert r_nat.stdout == r_subi.stdout, (
                f"{rel} output mismatch!\n--- subi ---\n{r_subi.stdout}\n--- native ---\n{r_nat.stdout}"
            )
        print(f"  PASS parity: {rel}")


def test_dyn_try_methods_builtins():
    parity_prog = r'''
import "json"
import "strings"

fn dyn_echo(x) {
    return x
}

# 1. TYPE_GENERIC / mixed arrays / JSON edge cases
let mix = [1, "two", true, null, [3, 4], {"k": "v"}]
println(len(mix))
println(type(mix[0]), type(mix[1]), type(mix[2]), type(mix[3]), type(mix[4]), type(mix[5]))
println(mix[-1]["k"])
println(mix[4][1])
for elem in mix {
    println(type(elem), str(elem))
}
mix[0] = "one"
println(mix[0])
let popped = pop(mix)
println(type(popped), popped["k"])
println(mix[3] == null, mix[3] != null, mix[2] == true, mix[2] == 1)

let j = json_parse("{\"arr\":[null,false,42,\"hi\"],\"empty\":[]}")
println(j["arr"][0] == null, j["arr"][1], j["arr"][2] + 8, j["arr"][3] + "!")
println(len(j["empty"]))
let dj = dyn_echo(j)
dj["added"] = 99
println(dj["added"], has_key(dj, "added"))

# 2. try / catch / finally / throw (incl. mutation before throw, nested, runtime error, return/break unwind)
let x = 1
try {
    x = 2
    throw "boom"
    x = 3
} catch (e) {
    println("caught:", type(e), e, "x=", x)
}

try {
    throw 404
} catch (err) {
    println("code:", type(err), err, err == 404)
}

# 3. Method calls (subi-compatible)
let s = "  Hello,World,Sub  "
println(s.trim().lower())
println(s.trim().upper())
println("abcdef".substring(2), "a-b-c".replace("-", ":"))
println("a,b,c".split(",").join("|"), "a,b".contains(","))
let arr = [10, 20, 30]
arr.push(40)
println(arr.length(), arr.pop())

# 4. Crypto & exec builtins
println(hmac_sha256("key", "The quick brown fox jumps over the lazy dog"))
let long_key = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef_EXTRA_BYTES"
println(len(hmac_sha256(long_key, "msg")), ct_equal("abc", "abc"), ct_equal("abc", "abd"), ct_equal("ab", "abc"))
let ex = exec("echo hi_exec && exit 7")
println(ex.code, trim(ex.out))
'''
    extras_prog = r'''
import "json"
let mix = [10, "two", true, null, 50]
let rem = remove(mix, 1)
println(type(rem), rem)
let sl = slice(mix, 1, 4)
println(len(sl), type(sl[0]), str(sl[0]), type(sl[1]), sl[2])
println("hello&world".find("&"), "hello".find("l", 3), "hello".starts_with("he"), "hello".ends_with("lo"))
println(find("hello", "ll"), starts_with("sub", "su"), ends_with("sub", "ub"), substr("abcdef", 1, 4))
let arr = [1, 2, 3, 4]
arr.append(5)
println(arr.remove(1), arr.slice(1, 4).join(","), arr.length())
arr.clear()
println(len(arr))
let obj = {"a": 1, "b": 2}
println(obj.has_key("a"), delete_key(obj, "a"), obj.has_key("a"), len(keys(obj)))
obj.clear()

# Dynamic TYPE_GENERIC indexed assignment (object and array, plain and compound)
let d_obj_wrap = {"inner": {"x": 10}}
let d_obj = d_obj_wrap["inner"]
d_obj["y"] = "hello"
d_obj["x"] += 5
println(d_obj_wrap["inner"]["x"], d_obj_wrap["inner"]["y"])
let d_arr_wrap = {"items": [1, 2, 3]}
let d_arr = d_arr_wrap["items"]
d_arr[1] = 20
d_arr[2] += 7
println(d_arr_wrap["items"][0], d_arr_wrap["items"][1], d_arr_wrap["items"][2])

# Object methods (has_key/delete_key/clear/keys) and nullable return helper
fn maybe_obj(flag: bool) {
    if flag { return null }
    return {"name": "ok"}
}
let mo = maybe_obj(false)
println(mo["name"])
let om = {"a": 1, "b": 2, "c": 3}
println(om.has_key("a"), delete_key(om, "a"), om.has_key("a"), om.delete_key("b"), delete_key(om, "missing"), len(om.keys()))
om.clear()
println(len(keys(om)))
let ac = [1, 2, 3]
ac.clear()
println(len(ac))
push(ac, 9)
clear(ac)
println(len(ac))
println(len(obj))
println(bool(0), bool(1), bool(""), bool("x"), bool([]), bool([1]), bool({}), bool({"a":1}), bool(null))
try {
    throw "err1"
} catch (fe) {
    println("cf:", fe)
} finally {
    println("finally1")
}
try {
    let a = [10, 20]
    println(a[5])
} catch (rt_err) {
    println("rt_caught:", contains(rt_err, "index"))
}

fn try_ret_test(): int {
    try {
        return 77
    } finally {
        println("finally_on_return")
    }
    return 0
}
let tret = try_ret_test()
println("ret:", tret)

for i in range(0, 4) {
    try {
        if i == 1 { continue }
        if i == 2 { break }
        println("loop_i:", i)
    } finally {
        println("finally_loop:", i)
    }
}

try {
    try {
        throw "rethrow_me"
    } finally {
        println("inner_finally")
    }
} catch (outer_e) {
    println("outer_caught:", outer_e)
}

# Dynamic arithmetic, unary neg, compound assignments, slice(dyn), contains, find bounds, catch member
let mix2 = [1, "two", true, null, 3.5]
mix2[0] += 9
mix2[1] += "!"
println(mix2[0], mix2[1])
println(mix2[0] - 3, mix2[0] * 2, mix2[0] / 4, mix2[0] % 3, -mix2[0], -mix2[4])
println(mix2[4] + 1.5, mix2[4] - 0.5, mix2[4] * 2, mix2[4] / 2)
let dv = mix2[4]
dv += 1.5
dv -= 1.0
dv *= 2
dv /= 4
println(dv)
let n_acc = 10
n_acc += mix2[0]
println(n_acc)
println(contains(mix2, "two!"), contains(mix2, "nope"), contains(mix2, null), contains(split("a,b", ","), "a"), contains(split("a,b", ","), "c"))
println(find("hello", "l", 99), find("hello", "l", -5), find("hello", "", 5), find("hello", "", 6))
try {
    throw {"msg": "oops", "code": 500}
} catch (ce) {
    println(type(ce), ce["msg"], ce["code"], ce.code)
}
let jp_sl = json_parse("{\"deps\":[\"a\",\"b\"]}")
let sl_dyn = slice(jp_sl["deps"], 0, 2)
println(len(sl_dyn), sl_dyn[0], sl_dyn[1], contains(jp_sl["deps"], "b"), contains(jp_sl["deps"], "z"))
'''
    with tempfile.TemporaryDirectory() as d:
        sb = os.path.join(d, "combo_parity.sb")
        exe = os.path.join(d, "combo_parity")
        with open(sb, "w") as f:
            f.write(parity_prog)
        compile_native(sb, exe)
        clean_env = {"PATH": "/nonexistent"}
        r_nat = run_bin([exe], env=clean_env, cwd=d)
        r_subi = run_bin([SUBI, sb], env=clean_env, cwd=d)
        assert r_nat.returncode == 0, f"combo native failed ({r_nat.returncode}): {r_nat.stdout}\n{r_nat.stderr}"
        assert r_subi.returncode == 0, f"combo subi failed ({r_subi.returncode}): {r_subi.stdout}\n{r_subi.stderr}"
        assert r_nat.stdout == r_subi.stdout, (
            f"combo parity mismatch!\n--- subi ---\n{r_subi.stdout}\n--- native ---\n{r_nat.stdout}"
        )
        assert "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8" in r_nat.stdout

        sb2 = os.path.join(d, "native_extras.sb")
        exe2 = os.path.join(d, "native_extras")
        with open(sb2, "w") as f:
            f.write(extras_prog)
        compile_native(sb2, exe2)
        r2 = run_bin([exe2], env=clean_env, cwd=d)
        assert r2.returncode == 0, f"extras failed: {r2.stderr}"
        expected2 = (
            "string two\n"
            "3 bool true null 50\n"
            "5 3 true true\n"
            "2 true true bcd\n"
            "2 3,4,5 4\n"
            "0\n"
            "true true false 1\n"
            "15 hello\n"
            "1 20 10\n"
            "ok\n"
            "true true false true false 1\n"
            "0\n"
            "0\n"
            "0\n"
            "0\n"
            "false true false true false true false true false\n"
            "cf: err1\n"
            "finally1\n"
            "rt_caught: true\n"
            "finally_on_return\n"
            "ret: 77\n"
            "loop_i: 0\n"
            "finally_loop: 0\n"
            "finally_loop: 1\n"
            "finally_loop: 2\n"
            "inner_finally\n"
            "outer_caught: rethrow_me\n"
            "10 two!\n"
            "7 20 2 1 -10 -3.5\n"
            "5 3 7 1.75\n"
            "2\n"
            "20\n"
            "true false true true false\n"
            "-1 2 5 -1\n"
            "object oops 500 500\n"
            "2 a b true false\n"
        )
        assert r2.stdout == expected2, f"extras mismatch:\n{r2.stdout!r}\nexpected:\n{expected2!r}"
    print("  PASS combo + native_extras (TYPE_GENERIC + try/catch/finally/throw + methods + builtins + PATH=/nonexistent)")


def test_stdlib_subpkg_parity():
    prog = r'''
import "cli"
import "fs"
import "json"
import "semver"
import "url"
import "encoding"
import "ini"
import "csv"
import "glob"
import "format"
import "path"
import "hash"
import "http"
import "testing"

let argv = ["prog", "--flag", "-s", "--port=8080", "install", "pkg"]
println(cli_has_flag(argv, "--flag", "-f"), cli_has_flag(argv, "--none", "-s"))
println(cli_get_option(argv, "--port", "80"), cli_get_int(argv, "--port", 80))
println(cli_command(argv), join(cli_positionals(argv), ","))
println(semver_compare("1.2.3", "1.2.10"), semver_satisfies("1.5.0", "^1.2.0"), semver_satisfies("2.0.0", "^1.2.0"))
println(hex_encode_str("Sub"), hex_decode_str("537562"))
println(base64_encode_str("hello"), base64_decode_str("aGVsbG8="))
println(url_encode("a b+c"), url_decode("a%20b%2Bc"), rot13("Hello"))
println(url_scheme("https://example.com:8443/a/b?x=1#f"), url_host("https://example.com:8443/a/b?x=1#f"), query_get("a=1&b=hello", "b"))
println(glob_match("*.sb", "main.sb"), glob_match("src/**/a?.sb", "src/x/ab.sb"))
println(fmt("hi {} #{}", ["world", 42]))
println(path_join(["a", "b", "c.sb"]), normalize("a/./b/../c"))
println(http_status_text(404), http_route_match("/api/v1", "/api"))
let parsed = json_parse("{\"name\":\"demo\",\"deps\":[\"a\",\"b\"],\"ok\":true,\"n\":null}")
println(json_stringify(parsed))
println(json_stringify(123), json_stringify("hi"), json_stringify(null))
assert_eq(parsed["name"], "demo", "json name")
assert_ne(parsed["ok"], false, "json ok")
summary()
'''
    with tempfile.TemporaryDirectory() as d:
        sb = os.path.join(d, "stdlib_subpkg.sb")
        exe = os.path.join(d, "stdlib_subpkg")
        with open(sb, "w") as f:
            f.write(prog)
        compile_native(sb, exe)
        r_nat = run_bin([exe], cwd=d)
        r_subi = run_bin([SUBI, sb], cwd=d)
        assert r_nat.returncode == 0, f"stdlib_subpkg native failed: {r_nat.stderr}"
        assert r_subi.returncode == 0, f"stdlib_subpkg subi failed: {r_subi.stderr}"
        assert r_nat.stdout == r_subi.stdout, (
            f"stdlib_subpkg parity mismatch!\n--- subi ---\n{r_subi.stdout}\n--- native ---\n{r_nat.stdout}"
        )
    print("  PASS stdlib_subpkg_parity (cli/fs/json/semver/url/encoding/ini/csv/glob/format/path/hash/http/testing)")


def test_input_and_uncaught_throw():
    with tempfile.TemporaryDirectory() as d:
        sb_in = os.path.join(d, "in.sb")
        exe_in = os.path.join(d, "in_bin")
        with open(sb_in, "w") as f:
            f.write('let a = input("Name:")\nlet b = input()\nprintln(a + ":" + b)\n')
        compile_native(sb_in, exe_in)
        r = run_bin([exe_in], stdin_text="alice\r\nbob\n")
        assert r.returncode == 0
        assert r.stdout == "Name:alice:bob\n", f"unexpected input stdout: {r.stdout!r}"

        long_line = "a" * 9000
        for data, expected in [(long_line + "\r\nbob", long_line + ":bob"), ("", ":")]:
            r = run_bin([exe_in], stdin_text=data)
            assert r.returncode == 0 and r.stdout == f"Name:{expected}\n"

        sb_unc = os.path.join(d, "unc.sb")
        exe_unc = os.path.join(d, "unc_bin")
        with open(sb_unc, "w") as f:
            f.write('throw "fatal_msg"\n')
        compile_native(sb_unc, exe_unc)
        r_u = run_bin([exe_unc])
        assert r_u.returncode == 1, f"uncaught throw rc={r_u.returncode}"
        assert "fatal_msg" in r_u.stderr, f"uncaught throw stderr={r_u.stderr!r}"
    print("  PASS input() + uncaught throw")


def test_nir_cross_arches():
    sys.path.insert(0, os.path.join(ROOT, "tests"))
    import test_native_all_arches as emu

    orig_sys = emu.handle_linux_syscall
    open_fds = {}

    def read_cstr(mem, addr):
        out = bytearray()
        while True:
            b = mem.r8(addr)
            if b == 0:
                break
            out.append(b)
            addr += 1
        return out.decode("utf-8", errors="replace")

    def fs_syscall(mem, stdout_buf, stderr_buf, nr, a0, a1, a2, a3, abi):
        if abi == "generic":
            SYS_OPENAT, SYS_CLOSE, SYS_READ, SYS_MKDIRAT, SYS_UNLINKAT, SYS_GETDENTS64, SYS_WRITE, SYS_GETCWD = 56, 57, 63, 34, 35, 61, 64, 17
        elif abi == "arm32":
            SYS_OPENAT, SYS_CLOSE, SYS_READ, SYS_MKDIRAT, SYS_UNLINKAT, SYS_GETDENTS64, SYS_WRITE, SYS_GETCWD = 322, 6, 3, 323, 328, 217, 4, 183
        elif abi == "i386":
            SYS_OPENAT, SYS_CLOSE, SYS_READ, SYS_MKDIRAT, SYS_UNLINKAT, SYS_GETDENTS64, SYS_WRITE, SYS_GETCWD = 295, 6, 3, 296, 301, 220, 4, 183
        else:
            return orig_sys(mem, stdout_buf, stderr_buf, nr, a0, a1, a2, a3, abi)

        if nr == SYS_GETCWD:
            cb = (os.getcwd() + "\x00").encode("utf-8")
            if len(cb) > a1:
                return -34, None
            mem.write_bytes(a0, cb)
            return len(cb), None

        if nr == SYS_OPENAT:
            path = read_cstr(mem, a1)
            flags = emu.s32(a2)
            mode = a3 & 0o777
            try:
                os_flags = os.O_RDONLY
                if flags & 1:
                    os_flags = os.O_WRONLY
                elif flags & 2:
                    os_flags = os.O_RDWR
                if flags & 64:
                    os_flags |= os.O_CREAT
                if flags & 512:
                    os_flags |= os.O_TRUNC
                if flags & 1024:
                    os_flags |= os.O_APPEND
                fd = os.open(path, os_flags, mode or 0o644)
                open_fds[fd] = (path, 0)
                return fd, None
            except OSError as e:
                return -e.errno, None
        if nr == SYS_CLOSE:
            fd = emu.s32(a0)
            if fd >= 3:
                open_fds.pop(fd, None)
                try:
                    os.close(fd)
                    return 0, None
                except OSError as e:
                    return -e.errno, None
            return 0, None
        if nr == SYS_READ:
            fd = emu.s32(a0)
            try:
                data = os.read(fd, a2)
                mem.write_bytes(a1, data)
                return len(data), None
            except OSError as e:
                return -e.errno, None
        if nr == SYS_WRITE and emu.s32(a0) >= 3:
            fd = emu.s32(a0)
            data = mem.read_bytes(a1, a2)
            try:
                return os.write(fd, data), None
            except OSError as e:
                return -e.errno, None
        if nr == SYS_MKDIRAT:
            path = read_cstr(mem, a1)
            try:
                os.mkdir(path, a2 & 0o777)
                return 0, None
            except OSError as e:
                return -e.errno, None
        if nr == SYS_UNLINKAT:
            path = read_cstr(mem, a1)
            flags = emu.s32(a2)
            try:
                if flags & 0x200:
                    os.rmdir(path)
                else:
                    os.unlink(path)
                return 0, None
            except OSError as e:
                return -e.errno, None
        if nr == SYS_GETDENTS64:
            fd = emu.s32(a0)
            path, pos = open_fds.get(fd, (None, 0))
            if path is None or not os.path.isdir(path):
                return -20, None
            if pos > 0:
                return 0, None
            entries = [".", ".."] + sorted(os.listdir(path))
            buf = bytearray()
            for idx, name in enumerate(entries):
                nb = name.encode() + b"\x00"
                reclen = (19 + len(nb) + 7) & ~7
                ent = bytearray(reclen)
                struct.pack_into("<QqHB", ent, 0, idx + 1, idx + 1, reclen,
                                 4 if os.path.isdir(os.path.join(path, name)) else 8)
                ent[19:19 + len(nb)] = nb
                buf.extend(ent)
            if len(buf) > a2:
                return -22, None
            mem.write_bytes(a1, bytes(buf))
            open_fds[fd] = (path, 1)
            return len(buf), None
        return orig_sys(mem, stdout_buf, stderr_buf, nr, a0, a1, a2, a3, abi)

    def run_emu(mem, entry, arch, ptr_sz, argv_strs, env_strs):
        cur = 0x7FFF0800
        argv_ptrs = []
        for s in argv_strs:
            b = s.encode() + b"\x00"
            mem.write_bytes(cur, b)
            argv_ptrs.append(cur)
            cur += len(b)
        env_ptrs = []
        for s in env_strs:
            b = s.encode() + b"\x00"
            mem.write_bytes(cur, b)
            env_ptrs.append(cur)
            cur += len(b)
        words = [len(argv_ptrs)] + argv_ptrs + [0] + env_ptrs + [0]
        for i, wv in enumerate(words):
            if ptr_sz == 8:
                mem.w64(0x7FFF0000 + i * 8, wv)
            else:
                mem.w32(0x7FFF0000 + i * 4, wv)
        if arch == "aarch64-linux":
            return emu.run_aarch64(mem, entry)
        if arch == "arm32-linux":
            return emu.run_arm32(mem, entry)
        if arch == "riscv64-linux":
            return emu.run_riscv(mem, entry, xlen=64)
        if arch == "riscv32-linux":
            return emu.run_riscv(mem, entry, xlen=32)
        if arch == "x86-linux":
            return emu.run_x86_32(mem, entry)
        raise ValueError(arch)

    prog_tmpl = r'''
import "fs"

println("argc:", len(args()))
if len(args()) > 0 { println("arg0:", args()[0]) }
println("env:", env("SUB_NIR_TEST"))

let root = "__TMP_ROOT__"
ensure_dir(root + "/sub")
write_file(root + "/a.txt", "hello")
append_file(root + "/a.txt", " world")
println("read:", read_file(root + "/a.txt"))
println("is_dir_dir:", is_dir(root + "/sub"), "is_dir_file:", is_dir(root + "/a.txt"))
let items = list_dir(root)
println("list_len:", len(items))
write_bytes(root + "/b.bin", [65, 66, 67])
let rb = read_bytes(root + "/b.bin")
println("bytes:", len(rb), rb[0], rb[1], rb[2])
println("sha_file:", sha256_file(root + "/b.bin"))
println("cwd_ok:", len(cwd()) > 0)
remove(root + "/a.txt")
remove(root + "/b.bin")
remove(root + "/sub")
remove(root)
println("gone:", file_exists(root))
'''
    args_env_prog = (
        'let a = args()\nprintln("argc:", len(a))\n'
        'if len(a) > 0 { println("arg0:", a[0]) }\n'
        'println("env:", env("SUB_NIR_TEST"))\n'
    )
    arches = [
        ("aarch64-linux", 8),
        ("arm32-linux", 4),
        ("riscv64-linux", 8),
        ("riscv32-linux", 4),
        ("x86-linux", 4),
    ]
    emu.handle_linux_syscall = fs_syscall
    try:
        for target, ptr_sz in arches:
            with tempfile.TemporaryDirectory() as d:
                root_dir = os.path.join(d, "nir_fs_tmp")
                sb = os.path.join(d, "nir_fs.sb")
                exe = os.path.join(d, "nir_fs")
                with open(sb, "w") as f:
                    f.write(prog_tmpl.replace("__TMP_ROOT__", root_dir))
                compile_native(sb, exe, target=target)
                mem, entry = emu.load_and_validate_elf(exe, target)
                rc, out, err = run_emu(
                    mem, entry, target, ptr_sz,
                    ["./nir_fs", "hello_arg"], ["FOO=bar", "SUB_NIR_TEST=ok_val"]
                )
                out_s = out.decode("utf-8", errors="replace")
                expected = (
                    "argc: 1\n"
                    "arg0: hello_arg\n"
                    "env: ok_val\n"
                    "read: hello world\n"
                    "is_dir_dir: true is_dir_file: false\n"
                    "list_len: 2\n"
                    "bytes: 3 65 66 67\n"
                    "sha_file: b5d4045c3f466fa91fe2cc6abe79232a1a57cdf104f7a26e716e0a1e2789df78\n"
                    "cwd_ok: true\n"
                    "gone: false\n"
                )
                assert rc == 0 and out_s == expected, f"{target} emu rc={rc}: {out_s!r} err={err!r}"

                # Also verify argc=0 and argc=1 (where 64-bit <4GB stack heuristic previously failed)
                sb_ae = os.path.join(d, "ae.sb")
                exe_ae = os.path.join(d, "ae")
                with open(sb_ae, "w") as f:
                    f.write(args_env_prog)
                compile_native(sb_ae, exe_ae, target=target)
                for argv_s in [["./ae"], []]:
                    mem2, entry2 = emu.load_and_validate_elf(exe_ae, target)
                    rc2, out2, _ = run_emu(mem2, entry2, target, ptr_sz, argv_s, ["SUB_NIR_TEST=ok_val"])
                    assert rc2 == 0 and out2 == b"argc: 0\nenv: ok_val\n", (
                        f"{target} argv={argv_s} failed: rc={rc2} out={out2!r}"
                    )
                print(f"  PASS NIR {target} (executed FS + args/env argc=0,1,2 on CPU emulator)")
    finally:
        emu.handle_linux_syscall = orig_sys


def test_native_json_cwd_sha256_file():
    import hashlib
    with tempfile.TemporaryDirectory() as d:
        bin_path = os.path.join(d, "sample.bin")
        payload = b"\x00\x01\x02SUBPKG\x00\xff\xfe\x00END"
        with open(bin_path, "wb") as f:
            f.write(payload)
        want_sha = hashlib.sha256(payload).hexdigest()
        missing_path = os.path.join(d, "does_not_exist.bin")
        prog = (
            'import "json"\n'
            'println("jv1=", json_valid("{\\"a\\":[1,true,null]}"))\n'
            'println("jv2=", json_valid("[1,2,3]"))\n'
            'println("jv3=", json_valid("{bad"))\n'
            'println("jv4=", json_valid("{\\"a\\":1} x"))\n'
            'println("jv5=", json_valid("   "))\n'
            'let m = json_parse("{\\"name\\":\\"kit\\",\\"port\\":8080,\\"ok\\":true,\\"deps\\":{\\"u\\":\\"^1\\"},\\"tags\\":[\\"a\\",\\"b\\"]}")\n'
            'println(json_get_str(m, "name", "x"), json_get_str(m, "miss", "fb"))\n'
            'println(json_get_int(m, "port", 0), json_get_int(m, "miss", 42))\n'
            'println(json_get_bool(m, "ok", false), json_get_bool(m, "miss", true))\n'
            'let deps = json_get_obj(m, "deps")\n'
            'println(json_get_str(deps, "u", ""))\n'
            'let tags = json_get_arr(m, "tags")\n'
            'println(len(tags), tags[0], tags[1])\n'
            'let nums = json_parse_array("[10,20,30]")\n'
            'println(len(nums), int(nums[0]) + int(nums[1]) + int(nums[2]))\n'
            'println("cwd=", cwd())\n'
            f'println("sha=", sha256_file("{bin_path}"))\n'
            f'println("miss=", len(sha256_file("{missing_path}")))\n'
        )
        sb = os.path.join(d, "jcs.sb")
        exe = os.path.join(d, "jcs")
        with open(sb, "w") as f:
            f.write(prog)
        compile_native(sb, exe)
        r_nat = run_bin([exe], cwd=d)
        r_subi = run_bin([SUBI, sb], cwd=d)
        assert r_nat.returncode == 0, f"jcs native failed ({r_nat.returncode}): {r_nat.stderr}"
        assert r_subi.returncode == 0, f"jcs subi failed ({r_subi.returncode}): {r_subi.stderr}"
        assert r_nat.stdout == r_subi.stdout, (
            f"jcs parity mismatch!\n--- subi ---\n{r_subi.stdout}\n--- native ---\n{r_nat.stdout}"
        )
        assert f"sha= {want_sha}\n" in r_nat.stdout
        assert f"cwd= {os.path.realpath(d)}\n" in r_nat.stdout or f"cwd= {d}\n" in r_nat.stdout
    print("  PASS native json_valid/json_get_*/json_parse_array + cwd() + sha256_file() parity")


if __name__ == "__main__":
    print("=== SUB Native Compiler Readiness Tests ===")
    test_parity_suites()
    test_dyn_try_methods_builtins()
    test_stdlib_subpkg_parity()
    test_native_json_cwd_sha256_file()
    test_input_and_uncaught_throw()
    test_nir_cross_arches()
    print("ALL NATIVE READINESS TESTS PASSED!")
