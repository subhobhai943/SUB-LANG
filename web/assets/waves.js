// Draw the particle field at the current viewport resolution, only on resize.
const field = document.querySelector('#waves');
const ctx = field.getContext('2d');
function drawWaves() {
  const w = field.clientWidth;
  const h = field.clientHeight;
  const scale = Math.min(devicePixelRatio, 2);
  field.width = w * scale;
  field.height = h * scale;
  ctx.scale(scale, scale);
  let seed = 97;
  function random() {
    seed = (seed * 16807) % 2147483647;
    return seed / 2147483647;
  }
  for (let i = 0; i < w * .48; i++) {
    const x = random() * w;
    const y = random() * h;
    const size = random() ** 4 * 2 + .5;
    ctx.fillStyle = 'rgba(80,184,255,' + random() * .75 + ')';
    ctx.fillRect(x, y, size, size);
  }
  for (const side of [-1, 1]) {
    ctx.save();
    if (side === 1) {
      ctx.translate(w, 0);
      ctx.scale(-1, 1);
    }
    const reach = w * .53;
    for (let row = 0; row < 96; row++) {
      const z = row / 96;
      for (let x = 0; x < reach; x += 4 + z * 4) {
        const t = x / reach;
        const phase = t * 8 + z * 4 + side * .65;
        const y = h * (.28 + z * .61 + t * .14 +
          .155 * Math.sin(phase - 2) + .065 * Math.cos(t * 13 - z * 5 + side));
        const opacity = (.19 + .75 * Math.pow(Math.cos(phase + 1), 6)) *
          (1 - t) ** 2 * (1 - z ** 4);
        ctx.fillStyle = 'rgba(35,166,255,' + opacity + ')';
        const size = 1.35 + z * 1.55;
        ctx.fillRect(x, y, size, size);
      }
    }
    ctx.restore();
  }
}
new ResizeObserver(drawWaves).observe(field);
