import Foundation
import SubProgram

// Keep calls serialized because the linked SUB program owns one arena.
public enum SubRunner {
    private static let lock = NSLock()

    public static func run(_ input: String = "") -> (status: Int32, output: String) {
        let bytes = input.utf8
        guard bytes.count <= 65536, !bytes.contains(0) else { return (64, "") }
        lock.lock()
        defer { lock.unlock() }
        let buffer = sub_input()!
        for (i, byte) in bytes.enumerated() { buffer[i] = byte }
        let status = sub_run(UInt32(bytes.count))
        let output = UnsafeBufferPointer(start: sub_output(), count: Int(sub_output_len()))
        return (status, String(decoding: output, as: UTF8.self))
    }
}
