(() => {
  const AudioEngine = window.AudioContext || window.webkitAudioContext;
  let audio, lastHover = 0;

  // Short frequency sweeps with soft attack and decay, generated locally.
  function sweep(from, to, length, volume, type = 'sine', delay = 0) {
    const start = audio.currentTime + delay;
    const osc = audio.createOscillator(), gain = audio.createGain();
    osc.type = type;
    osc.frequency.setValueAtTime(from, start);
    osc.frequency.exponentialRampToValueAtTime(to, start + length);
    gain.gain.setValueAtTime(0, start);
    gain.gain.linearRampToValueAtTime(volume, start + .005);
    gain.gain.exponentialRampToValueAtTime(.0001, start + length);
    osc.connect(gain).connect(audio.destination);
    osc.start(start);
    osc.stop(start + length);
  }
  document.addEventListener('click', event => {
    if (!AudioEngine || !event.isTrusted) return;
    audio ??= new AudioEngine();
    if (audio.state === 'suspended') audio.resume();
    const control = event.target.closest('button, a');
    if (!control) return;
    if (control.id === 'dragon') {
      sweep(170, 39, .68, .18, 'triangle');
      sweep(270, 1850, .45, .07);
      sweep(1450, 340, .48, .04, 'sine', .12);
    } else if (control.matches('.copy-btn')) {
      sweep(510, 1280, .21, .08);
    } else if (control.matches('[role="tab"], .target-item, .seg-btn')) {
      sweep(880, 310, .14, .08, 'triangle');
    } else {
      sweep(440, 155, .11, .08);
    }
  });
  document.addEventListener('pointerover', event => {
    if (audio?.state !== 'running' || event.pointerType !== 'mouse') return;
    const control = event.target.closest('button, a');
    if (!control || control.contains(event.relatedTarget) || performance.now() - lastHover < 80) return;
    lastHover = performance.now();
    sweep(840, 1150, .06, .022);
  });

  if ('IntersectionObserver' in window) {
    const observer = new IntersectionObserver(entries => {
      for (const entry of entries) {
        if (!entry.isIntersecting) continue;
        entry.target.classList.add('in-view');
        observer.unobserve(entry.target);
      }
    });
    document.querySelectorAll('.section-head, .toolchain-grid article, .lab-grid, .target-matrix, .dl-header, .hub-grid').forEach(item => {
      item.classList.add('reveal');
      observer.observe(item);
    });
  }
})();
