// Draw the dotted landscape in brightness groups to avoid a color change per particle.
(() => {
  const canvas = document.querySelector('#waves');
  const ctx = canvas.getContext('2d');
  const hero = canvas.parentElement;
  const dragon = document.querySelector('#dragon');
  const pointer = { x: 0, y: 0, strength: 0 };
  let width, height, stars, groups, visible = false, frame, previous, time = 0;
  let sparks = [], pulses = [];
  const moving = () => document.documentElement.dataset.motion === 'on';

  function resize() {
    width = canvas.clientWidth;
    height = canvas.clientHeight;
    const ratio = Math.min(devicePixelRatio, 1.5);
    canvas.width = width * ratio;
    canvas.height = height * ratio;
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    stars = Array.from({ length: width * .38 }, () => ({
      x: Math.random() * width, y: Math.random() * height, size: .6 + Math.random() ** 3 * 2
    }));
    groups = Array.from({ length: 16 }, () => []);
    for (const side of [-1, 1]) {
      for (let row = 0; row < 76; row++) {
        const z = row / 76;
        for (let x = 0; x < width * .5; x += 5 + z * 4) {
          const t = x / (width * .53);
          const phase = t * 8 + z * 4 + side * .65;
          const alpha = (.19 + .75 * Math.cos(phase + 1) ** 6) * (1 - t) ** 2 * (1 - z ** 4);
          if (alpha < .018) continue;
          groups[Math.round(alpha * 15)].push({
            x: side === 1 ? width - x : x, phase, side, size: 1.5 + z * 1.55,
            base: .28 + z * .61 + t * .14, bend: t * 13 - z * 5 + side
          });
        }
      }
    }
    draw(0);
  }

  function draw(dt) {
    ctx.clearRect(0, 0, width, height);
    pointer.strength += ((pointer.active ? 1 : 0) - pointer.strength) * (1 - Math.exp(-dt * 9));
    ctx.fillStyle = '#66cfff';
    for (const star of stars) {
      ctx.globalAlpha = .43 + .36 * Math.sin(star.x + time * star.size);
      ctx.fillRect(star.x, (star.y + time * star.size * 8) % height, star.size, star.size);
    }
    ctx.fillStyle = '#23a6ff';
    groups.forEach((points, i) => {
      ctx.globalAlpha = (i + .45) / 16;
      for (const p of points) {
        const wave = .155 * Math.sin(p.phase - 2 + .56 * Math.sin(time * .95 + p.side)) +
          .065 * Math.cos(p.bend + time * .83);
        const y = (p.base + wave) * height;
        const dx = p.x - pointer.x, dy = y - pointer.y;
        const force = pointer.strength * .8 * Math.max(0, 1 - (dx * dx + dy * dy) / 32000) ** 2;
        ctx.fillRect(p.x + dx * force, y + dy * force, p.size, p.size);
      }
    });
    ctx.strokeStyle = '#7deaff';
    for (const pulse of pulses) {
      const age = (time - pulse.start) / .85;
      ctx.globalAlpha = (1 - age) ** 2;
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.arc(pulse.x, pulse.y, pulse.radius + 200 * (1 - (1 - age) ** 3), 0, Math.PI * 2);
      ctx.stroke();
    }
    pulses = pulses.filter(p => time - p.start < .85);
    for (const s of sparks) {
      s.life -= dt;
      s.x += s.dx * dt;
      s.y += s.dy * dt;
      ctx.globalAlpha = Math.max(0, s.life / s.duration);
      ctx.fillStyle = s.color;
      ctx.fillRect(s.x, s.y, s.size, s.size);
    }
    sparks = sparks.filter(s => s.life > 0);
    ctx.globalAlpha = 1;
  }

  function animate(now) {
    const dt = Math.min(.05, (now - previous) / 1000);
    previous = now;
    time += dt;
    draw(dt);
    frame = requestAnimationFrame(animate);
  }
  function sync() {
    cancelAnimationFrame(frame);
    if (visible && moving() && !document.hidden) {
      previous = performance.now();
      frame = requestAnimationFrame(animate);
    }
  }
  new ResizeObserver(resize).observe(canvas);
  new IntersectionObserver(([entry]) => {
    visible = entry.isIntersecting;
    sync();
  }).observe(canvas);
  document.addEventListener('visibilitychange', sync);
  document.addEventListener('motionchange', sync);

  function spark(x, y, angle, radius, speed, duration) {
    if (sparks.length >= 400) return;
    const cos = Math.cos(angle), sin = Math.sin(angle);
    sparks.push({ x: x + radius * cos, y: y + radius * sin, dx: speed * cos, dy: speed * sin,
      size: 1 + Math.random() * 3, color: Math.random() < .5 ? '#42cbff' : '#c3faff',
      life: duration, duration });
  }
  hero.addEventListener('pointermove', event => {
    if (!moving()) return;
    const rect = canvas.getBoundingClientRect();
    pointer.x = event.clientX - rect.left;
    pointer.y = event.clientY - rect.top;
    pointer.active = true;
    spark(pointer.x, pointer.y, Math.random() * 6.28, 1, 34, .32);
  });
  hero.addEventListener('pointerleave', () => { pointer.active = false; });
  dragon.addEventListener('click', () => {
    if (!moving()) return;
    const rect = dragon.getBoundingClientRect(), bounds = canvas.getBoundingClientRect();
    const radius = rect.width / 2;
    const x = rect.left - bounds.left + radius, y = rect.top - bounds.top + rect.height / 2;
    pulses.push({x, y, radius, start: time});
    for (let i = 0; i < 100; i++) spark(x, y, i * 2.4, radius, 60 + Math.random() * 280, .5 + Math.random() * .6);
    dragon.animate([{scale: '.92'}, {scale: '1.1', filter: 'brightness(1.8)'}, {scale: '1'}],
      {duration: 520, easing: 'ease-out'});
  });
})();
