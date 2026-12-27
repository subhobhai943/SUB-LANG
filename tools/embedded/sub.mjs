// Pass a Uint8Array or ArrayBuffer. Each instance has its own memory.
export async function loadSub(bytes) {
  const { instance } = await WebAssembly.instantiate(bytes, {});
  const api = instance.exports;
  const encoder = new TextEncoder();
  const decoder = new TextDecoder();
  return (input = "") => {
    const data = encoder.encode(input);
    if (data.length > 65536 || data.includes(0)) return { status: 64, output: "" };
    new Uint8Array(api.memory.buffer, api.sub_input(), data.length).set(data);
    const status = api.sub_run(data.length);
    const output = new Uint8Array(api.memory.buffer, api.sub_output(), api.sub_output_len());
    return { status, output: decoder.decode(output) };
  };
}
