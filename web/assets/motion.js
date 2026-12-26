(function () {
  const toggle = document.getElementById('soundToggle');
  const sound = new Audio('assets/ui-chime.wav');
  sound.preload = 'auto';
  let enabled = false;

  if (toggle) {
    toggle.addEventListener('click', () => {
      enabled = !enabled;
      toggle.setAttribute('aria-pressed', String(enabled));
      toggle.textContent = enabled ? '◖ Sound on' : '◖ Sound off';
      if (enabled) playSound();
    });
  }

  function playSound() {
    if (!enabled) return;
    sound.currentTime = 0;
    sound.play().catch(() => {});
  }

  document.querySelectorAll('.showcase-tab, .os-tab, [data-install-os], [data-target-filter], .target-item').forEach(button => {
    button.addEventListener('click', playSound);
  });

  const reduceMotion = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  const revealItems = document.querySelectorAll('.section-head, .toolchain-grid article, .lab-grid, .target-matrix, .dl-header, .hub-grid');
  if (!reduceMotion && 'IntersectionObserver' in window) {
    const observer = new IntersectionObserver(entries => {
      entries.forEach(entry => {
        if (!entry.isIntersecting) return;
        entry.target.classList.add('in-view');
        observer.unobserve(entry.target);
      });
    }, { threshold: 0.12 });
    revealItems.forEach(item => {
      item.classList.add('reveal');
      observer.observe(item);
    });
  }

  const art = document.querySelector('.compiler-art');
  if (art && !reduceMotion && window.matchMedia('(pointer: fine)').matches) {
    art.addEventListener('pointermove', event => {
      const bounds = art.getBoundingClientRect();
      const x = (event.clientX - bounds.left) / bounds.width - 0.5;
      const y = (event.clientY - bounds.top) / bounds.height - 0.5;
      art.style.setProperty('--pointer-x', `${x * 10}px`);
      art.style.setProperty('--pointer-y', `${y * 10}px`);
    });
    art.addEventListener('pointerleave', () => {
      art.style.setProperty('--pointer-x', '0px');
      art.style.setProperty('--pointer-y', '0px');
    });
  }
})();
