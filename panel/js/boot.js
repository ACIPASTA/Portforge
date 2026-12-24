/* Runs before the first paint so the page never flashes in the wrong theme. */
(function () {
  var theme = null;
  try { theme = localStorage.getItem('pf-theme'); } catch (e) { /* storage may be off */ }
  if (theme !== 'light' && theme !== 'dark') {
    theme = window.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light';
  }
  document.documentElement.dataset.theme = theme;
})();
