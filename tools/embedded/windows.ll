; Freestanding console host. Pass a single request as raw UTF-8 on stdin.
declare ptr @sub_input()
declare ptr @sub_output()
declare i32 @sub_output_len()
declare i32 @sub_run(i32)
declare dllimport x86_stdcallcc ptr @GetStdHandle(i32)
declare dllimport x86_stdcallcc i32 @ReadFile(ptr,ptr,i32,ptr,ptr)
declare dllimport x86_stdcallcc i32 @WriteFile(ptr,ptr,i32,ptr,ptr)
declare dllimport x86_stdcallcc void @ExitProcess(i32) noreturn
declare dllimport x86_stdcallcc i32 @GetLastError()
@_fltused = global i32 0

; SIZE_T differs on the two architectures. The driver substitutes its type.
define ptr @memset(ptr %base, i32 %byte, SIZE_T %size) {
  %value = trunc i32 %byte to i8
  br label %loop
loop:
  %i = phi SIZE_T [0, %0], [%next, %body]
  %end = icmp eq SIZE_T %i, %size
  br i1 %end, label %done, label %body
body:
  %p = getelementptr i8, ptr %base, SIZE_T %i
  store volatile i8 %value, ptr %p
  %next = add SIZE_T %i, 1
  br label %loop
done:
  ret ptr %base
}

define void @start() noreturn {
  %amount = alloca i32
  %extra = alloca i8
  %in = call x86_stdcallcc ptr @GetStdHandle(i32 -10)
  %buf = call ptr @sub_input()
  br label %read
read:
  %n = phi i32 [0, %0], [%total, %advance]
  %full = icmp eq i32 %n, 65536
  %dest = getelementptr i8, ptr %buf, i32 %n
  %dst = select i1 %full, ptr %extra, ptr %dest
  %left = sub i32 65536, %n
  %want = select i1 %full, i32 1, i32 %left
  %ok = call x86_stdcallcc i32 @ReadFile(ptr %in,ptr %dst,i32 %want,ptr %amount,ptr null)
  %error = icmp eq i32 %ok, 0
  br i1 %error, label %check, label %got
check:
  %code = call x86_stdcallcc i32 @GetLastError()
  %eof = icmp eq i32 %code, 109
  br i1 %eof, label %run, label %io
got:
  %bytes = load i32, ptr %amount
  %done = icmp eq i32 %bytes, 0
  br i1 %done, label %run, label %advance
advance:
  %total = add i32 %n, %bytes
  br i1 %full, label %invalid, label %read
run:
  %rc = call i32 @sub_run(i32 %n)
  %out = call x86_stdcallcc ptr @GetStdHandle(i32 -11)
  %base = call ptr @sub_output()
  %len = call i32 @sub_output_len()
  br label %write
write:
  %i = phi i32 [0, %run], [%next, %send]
  %end = icmp eq i32 %i, %len
  br i1 %end, label %exit, label %send
send:
  %p = getelementptr i8, ptr %base, i32 %i
  %remaining = sub i32 %len, %i
  %sent = call x86_stdcallcc i32 @WriteFile(ptr %out,ptr %p,i32 %remaining,ptr %amount,ptr null)
  %count = load i32, ptr %amount
  %next = add i32 %i, %count
  %failed = icmp eq i32 %sent, 0
  %empty = icmp eq i32 %count, 0
  %bad = or i1 %failed, %empty
  br i1 %bad, label %io, label %write
exit:
  call x86_stdcallcc void @ExitProcess(i32 %rc)
  unreachable
invalid:
  call x86_stdcallcc void @ExitProcess(i32 64)
  unreachable
io:
  call x86_stdcallcc void @ExitProcess(i32 74)
  unreachable
}
