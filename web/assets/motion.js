(function () {
  const toggle = document.getElementById('soundToggle');
  if (!toggle) return;
  const sound = new Audio('assets/ui-chime.wav');
  sound.preload = 'auto';
  let enabled = false;
  toggle.addEventListener('click', () => {
    enabled = !enabled;
    toggle.setAttribute('aria-pressed', String(enabled));
    toggle.textContent = enabled ? '◖ Sound on' : '◖ Sound off';
    if (enabled) {
      sound.currentTime = 0;
      sound.play().catch(() => {});
    }
  });
  document.querySelectorAll('.showcase-tab, .os-tab, [data-install-os]').forEach(button => {
    button.addEventListener('click', () => {
      if (!enabled) return;
      sound.currentTime = 0;
      sound.play().catch(() => {});
    });
  });
})();
