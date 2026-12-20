(() => {
  const owner = /^#owner=([0-9a-f]{48})$/.exec(location.hash);
  if (owner && ["127.0.0.1", "localhost", "[::1]"].includes(location.hostname)) {
    history.replaceState(null, "", location.pathname + location.search);
    sessionStorage.setItem("bluebookosOwner", owner[1]);
  }
  const canvas = document.getElementById("canvas");
  const showStatus = text => document.getElementById("status").textContent = text;
  canvas.addEventListener("contextmenu", event => event.preventDefault());
  canvas.focus();
  BluebookOSModule({
    canvas,
    // Serve this build with bluebookosd --www build/wasm for its model proxy.
    arguments: ["--llm", "/v1"],
    bluebookosStatus: showStatus,
    onAbort: () => showStatus("BluebookOS stopped. See the browser console.")
  }).catch(error => {
    console.error(error);
    showStatus("Could not start BluebookOS. See the browser console.");
  });
})();
