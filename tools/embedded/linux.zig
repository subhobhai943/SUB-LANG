// Optional Linux command-line host for the object targets. Zig 0.14.1.
// Read one request through EOF and pass the bytes unchanged to SUB.
const std = @import("std");
extern fn sub_input() [*]u8;
extern fn sub_output() [*]const u8;
extern fn sub_output_len() u32;
extern fn sub_run(n: u32) c_int;

pub fn main() u8 {
    const input = std.io.getStdIn();
    const n = input.readAll(sub_input()[0..65536]) catch return 74;
    if (n == 65536) {
        var extra: [1]u8 = undefined;
        if ((input.read(&extra) catch return 74) != 0) return 64;
    }
    const status = sub_run(@intCast(n));
    std.io.getStdOut().writeAll(sub_output()[0..sub_output_len()]) catch return 74;
    return @truncate(@as(u32, @bitCast(status)));
}
