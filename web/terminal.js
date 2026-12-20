'use strict';
(() => {
const byId = id => document.getElementById(id);
const cmd = byId('cmd'), stage = byId('stage'), sidebar = byId('sidebar');
const find = byId('find'), query = byId('query'), confirmHost = byId('confirm');
const loopback = ['127.0.0.1', 'localhost', '[::1]'].includes(location.hostname);
const canAttach = loopback || location.protocol === 'https:';
const hostRole = loopback ? 'Owner' : 'Guest';
// The owner file redirects with a fragment, never a query parameter. Clear
// it before startup requests, including when a link is opened on the LAN.
let owner = '', expired = false;
function rememberOwner(key) {
  owner = key;
  expired = !key;
  try {
    if (key) sessionStorage.setItem('bluebookosOwner', key);
    else sessionStorage.removeItem('bluebookosOwner');
  } catch { /* Storage disabled: keep access only until this page reloads. */ }
}
function consumeOwner() {
  if (!location.hash.startsWith('#owner=')) return;
  const match = /^#owner=([0-9a-f]{48})$/.exec(location.hash);
  history.replaceState(history.state, '', location.pathname + location.search);
  if (loopback && match) rememberOwner(match[1]);
}
consumeOwner();
if (loopback && !owner) {
  try {
    const saved = sessionStorage.getItem('bluebookosOwner');
    if (/^[0-9a-f]{48}$/.test(saved)) owner = saved;
  } catch { /* Storage disabled. */ }
}
window.addEventListener('hashchange', consumeOwner);
const mobile = matchMedia('(max-width:630px)');
const sessions = [];
let active, nextId = 1, fontSize = 15, filesOpen = !mobile.matches;
let cwd = '/home/user', epoch;
const paths = {
  plus:'M12 5v14M5 12h14', minus:'M5 12h14', close:'M6 6l12 12M6 18L18 6',
  up:'M5 12l7-7 7 7m-7-7v14', down:'M5 12l7 7 7-7m-7 7V5',
  enter:'M20 5v10H4m6-6-6 6 6 6', terminal:'M4 6l6 6-6 6m9 0h7',
  shield:'M12 2l8 3v6q0 7-8 11-8-4-8-11V5zM9 12l2 2 4-4',
  lan:'M9 3h6v5H9zM3 16h6v5H3zm12 0h6v5h-6zM12 8v4M6 16v-4h12v4',
  copy:'M8 8h13v13H8zM16 8V3H3v13h5',
  paste:'M9 5H5v16h14V5h-4M9 3h6v4H9zM9 12h6M9 16h4',
  folder:'M2 5h8l2 3h10v12H2zM2 11h20', file:'M5 3h9l5 5v13H5zM14 3v6h5',
  search:'M20 20l-5-5m2-5a7 7 0 1 1-14 0 7 7 0 1 1 14 0',
  clear:'M7 18l-4-4L14 3l7 7-8 8zm0-8 7 7M3 21h18',
  expand:'M4 9V4h5m6 0h5v5M4 15v5h5m6 0h5v-5',
  collapse:'M9 4v5H4m16 0h-5V4M4 15h5v5m6 0v-5h5',
  help:'M22 12a10 10 0 1 1-20 0 10 10 0 1 1 20 0M9 9c0-4 6-4 6 0 0 2-3 2-3 5m0 3h.01'
};
function icon(name) {
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('aria-hidden', 'true');
  const path = document.createElementNS(svg.namespaceURI, 'path');
  path.setAttribute('d', paths[name]);
  svg.append(path);
  return svg;
}
document.querySelectorAll('[data-icon]').forEach(button => {
  button.prepend(icon(button.dataset.icon));
  button.setAttribute('aria-label', button.title);
});
if (canAttach) {
  byId('host-label').textContent = 'Host (' + hostRole + ')';
  byId('host').setAttribute('aria-label', byId('host-label').textContent);
}
function note(message) { byId('notice').textContent = message; }
function safeLink(event, href) {
  if (!event.isTrusted || !/^https?:\/\//i.test(href)) return;
  const url = new URL(href);
  if (!url.username && !url.password && window.confirm('Open ' + url.href + '?'))
    window.open(url.href, '_blank', 'noopener,noreferrer');
}
const view = tab => tab.host || tab.book;
function focus() {
  if (!find.hidden) return query.focus();
  if (active.host) active.host.term.focus();
  else cmd.focus();
}
function fit() {
  const screen = view(active);
  const size = screen.fit.proposeDimensions();
  if (!size) return;
  const cols = Math.max(2, Math.min(500, size.cols));
  const rows = Math.max(2, Math.min(300, size.rows));
  screen.term.resize(cols, rows);
  byId('dimensions').textContent = cols + ' × ' + rows;
}
function screen(host) {
  // A separate xterm for the PTY keeps ANSI modes and data events isolated.
  const node = document.createElement('div');
  node.className = 'screen';
  stage.append(node);
  const term = new Terminal({
    fontFamily: getComputedStyle(document.body).getPropertyValue('--mono'),
    fontSize, lineHeight:1.2, scrollback:10000, cursorBlink:host,
    allowProposedApi:true, // The pinned search add-on uses xterm decorations.
    disableStdin:!host, convertEol:!host, linkHandler:{activate:safeLink},
    theme:{ background:'#101016', foreground:'#e4e2ed', cursor:'#ff469f',
      selectionBackground:'#833c6888', red:'#ff818d', green:'#97e1be', yellow:'#ffcc8e',
      blue:'#98bafe', magenta:'#ff80bd', cyan:'#8adce4' }
  });
  const fit = new FitAddon.FitAddon(), search = new SearchAddon.SearchAddon();
  term.loadAddon(fit);
  term.loadAddon(search);
  term.loadAddon(new WebLinksAddon.WebLinksAddon(safeLink));
  term.parser.registerOscHandler(52, () => true); // Clipboard access requires a user action.
  term.open(node);
  search.onDidChangeResults(({resultIndex, resultCount}) => {
    if (active && term === view(active).term)
      byId('count').textContent = resultCount ? (resultIndex + 1) + '/' + resultCount : '0';
  });
  if (!host) {
    term.write('\x1b[?25l');
    node.addEventListener('mouseup', () => {
      if (!term.hasSelection()) focus();
    });
  }
  return {node, term, fit, search, dispose() { term.dispose(); node.remove(); }};
}

function showProgress() {
  const line = active.host || active.opening ? '' : active.progress || '';
  const prefix = /^(Writing .+?)( · line \d+)  /.exec(line);
  const preview = byId('preview');
  byId('generation').hidden = !line;
  byId('preview-name').textContent = prefix ? prefix[1] : line && 'Generating';
  byId('preview-line').textContent = prefix ? prefix[2] : '';
  preview.textContent = prefix ? line.slice(prefix[0].length) : line;
  if (line) preview.scrollLeft = preview.scrollWidth;
}
function clearProgress(tab) {
  clearTimeout(tab.progressTimer);
  tab.progressTimer = null;
  tab.progress = '';
  if (active === tab) showProgress();
}
function update() {
  const host = !!active.host;
  showProgress();
  document.body.classList.toggle('host', host);
  byId('command').hidden = host;
  byId('keys').hidden = !host;
  sidebar.hidden = host || !filesOpen;
  byId('toggle-files').disabled = host;
  byId('toggle-files').setAttribute('aria-pressed', !sidebar.hidden);
  byId('host').disabled = !canAttach || active.busy;
  byId('host').setAttribute('aria-pressed', host);
  byId('host').title = !canAttach ? 'Host requires HTTPS or loopback' :
    host ? 'End host session (Ctrl Shift D)' : loopback ? 'Open an owner terminal on the server' :
    'Open a temporary, offline Linux guest terminal on this server';
  byId('status').textContent = host ? hostRole + ' shell' : active.opening ? 'Connecting…' :
    active.busy ? 'Working…' : 'BluebookOS';
  byId('new').disabled = sessions.length >= 4;
  byId('run').disabled = active.busy;
  cmd.readOnly = active.busy;
  byId('prompt').textContent = 'BluebookOS:' + cwd + '$';
  for (const tab of sessions) {
    tab.label.textContent = (tab.host ? hostRole : 'Terminal') + ' ' + tab.id;
    tab.el.classList.toggle('active', tab === active);
    tab.el.classList.toggle('host', !!tab.host);
    tab.close.disabled = (tab.busy && !tab.opening) || sessions.length === 1;
    tab.book.node.hidden = tab !== active || !!tab.host;
    if (tab.host) tab.host.node.hidden = tab !== active;
  }
  view(active).term.options.fontSize = fontSize;
  fit();
}
function activate(tab) {
  if (active) {
    closeSearch();
    active.input = cmd.value;
  }
  active = tab;
  cmd.value = tab.input;
  update();
  tab.el.scrollIntoView({block:'nearest', inline:'nearest'});
  note(tab.host ? 'Ctrl Shift D ends this host session' : '↑ ↓  Command history');
  focus();
}
function newTab() {
  if (sessions.length >= 4) return;
  const tab = {id:nextId++, el:document.createElement('div'), book:screen(false),
    label:document.createElement('span'), close:document.createElement('button'),
    history:[], position:0, input:'', draft:'', busy:false, opening:null, host:null};
  const select = document.createElement('button');
  select.append(icon('terminal'), tab.label);
  select.onclick = () => activate(tab);
  tab.close.className = 'close';
  tab.close.title = 'Close terminal ' + tab.id;
  tab.close.setAttribute('aria-label', tab.close.title);
  tab.close.append(icon('close'));
  tab.close.onclick = () => {
    if (tab.host && !window.confirm('End this host session and close the tab?')) return;
    disconnect(tab);
    const index = sessions.indexOf(tab);
    sessions.splice(index, 1);
    if (tab === active) activate(sessions[Math.max(0, index - 1)]);
    tab.book.dispose();
    tab.el.remove();
    update();
  };
  tab.el.className = 'tab';
  tab.el.append(select, tab.close);
  byId('tabs').append(tab.el);
  sessions.push(tab);
  activate(tab);
  tab.book.term.writeln('\x1b[1;38;2;255;70;159mBluebookOS\x1b[0m   \x1b[90mVirtual terminal\x1b[0m');
  tab.book.term.writeln('Use \x1b[36mhelp\x1b[0m for commands, \x1b[36mman NAME\x1b[0m for usage or \x1b[36mask TEXT\x1b[0m for chat.');
  tab.book.term.writeln('Create a text utility with \x1b[36mgenerate NAME DESCRIPTION\x1b[0m. Try \x1b[36mtidelock\x1b[0m to play.\r\n');
}

function applyState(data) {
  cwd = data.cwd;
  epoch = data.epoch;
  byId('path').textContent = cwd;
  byId('up').disabled = cwd === '/';
  if (!data.files) return;
  const list = byId('files');
  list.replaceChildren();
  for (const entry of data.files) {
    const folder = entry.kind === 'dir';
    const button = document.createElement('button');
    const label = document.createElement('span');
    label.textContent = entry.name;
    button.title = entry.name;
    button.append(icon(folder ? 'folder' : 'file'), label);
    button.firstChild.classList.toggle('folder', folder);
    const path = '"' + entry.name.replace(/["\\]/g, '\\$&') + '"';
    button.onclick = () => fileCommand((folder ? 'cd ' : 'cat ') + path);
    list.append(button);
  }
  if (!data.files.length) list.textContent = 'Empty directory';
}
function fileCommand(text) {
  if (mobile.matches) filesOpen = false;
  submit(text);
}
function clear() {
  if (active.host) active.host.term.clear();
  else {
    active.book.term.reset();
    active.book.term.write('\x1b[?25l');
  }
  focus();
}
function print(term, text) {
  // Limit virtual output to text and SGR styling. Host output has its own raw PTY.
  text = text.replace(/\x1b\[[0-9;:]{0,96}m|[\x00-\x08\x0b-\x1f\x7f-\x9f]/g,
    sequence => sequence.length > 1 ? sequence : '');
  term.write(text + '\x18\x1b[0m\x1b[?25l' + (text.endsWith('\n') ? '' : '\r\n'));
}
const headers = {'Content-Type':'application/json'};
const canStream = typeof ReadableStream !== 'undefined' && typeof TextDecoder !== 'undefined';
async function commandReply(response, tab) {
  if (!response.headers.get('Content-Type')?.startsWith('application/x-ndjson')) return response.json();
  const reader = response.body.getReader(), decoder = new TextDecoder();
  let pending = '', result;
  try {
    for (;;) {
      const {value, done} = await reader.read();
      const chunk = decoder.decode(value, {stream:!done});
      // Network chunks can split both UTF-8 sequences and JSON records.
      let start = 0;
      for (let end; (end = chunk.indexOf('\n', start)) >= 0; start = end + 1) {
        const record = JSON.parse(pending + chunk.slice(start, end));
        pending = '';
        if (typeof record.progress === 'string') {
          // Never feed generated code to xterm, command history or the file pane.
          tab.progress = record.progress.slice(0, 1024).replace(/[\x00-\x1f\x7f-\x9f]/g, ' ');
          if (tab === active) showProgress();
        } else if (record.result) result = record.result;
      }
      pending += chunk.slice(start);
      if (done) break;
    }
    if (!result || pending) throw new Error();
    return result;
  } catch {
    await reader.cancel().catch(() => {});
    throw new Error('Incomplete command response. Check the result before retrying.');
  } finally {
    reader.releaseLock();
  }
}
async function submit(text) {
  const tab = active, term = tab.book.term;
  if (tab.busy || tab.host || !text.trim()) return;
  if (text.trim() === 'attach') return requestHost();
  clearProgress(tab);
  if (tab.history.at(-1) !== text) tab.history.push(text);
  if (tab.history.length > 500) tab.history.shift();
  tab.position = tab.history.length;
  tab.draft = '';
  print(term, '\x1b[38;2;255;70;159mBluebookOS:' + cwd + '$\x1b[0m ' + text);
  tab.busy = true;
  update();
  note('');
  try {
    const response = await fetch('/api/input', {
      method:'POST', headers, body:JSON.stringify({text, mode:'terminal', stream:canStream,
                                                  cwd, epoch, cols:term.cols, rows:term.rows})
    });
    if (!response.ok) throw new Error(response.statusText);
    const data = await commandReply(response, tab);
    applyState(data);
    if (data.clear) {
      term.reset();
      term.write('\x1b[?25l');
    }
    for (const item of data.output) print(term, item);
    if (active === tab) {
      const hit = data.events.some(e => e.startsWith('bytecode.hit '));
      const compiled = data.events.some(e => e.startsWith('compile '));
      note(data.code ? 'Exit code ' + data.code : hit ? 'Ran cached plugin' : compiled ? 'Compiled plugin' : '');
    }
  } catch (error) {
    clearProgress(tab);
    print(term, 'Command failed. ' + error.message);
  } finally {
    // A fast generation may deliver its last line and result in one frame.
    if (tab.progress) tab.progressTimer = setTimeout(() => clearProgress(tab), 1500);
    tab.busy = false;
    update();
    if (active === tab) focus();
  }
}
byId('command').onsubmit = event => {
  event.preventDefault();
  if (active.busy) return;
  const text = cmd.value;
  cmd.value = '';
  submit(text);
};
cmd.onkeydown = event => {
  if (active.busy || event.isComposing) return;
  if (event.ctrlKey && event.key === 'l') {
    event.preventDefault();
    clear();
  }
  if (event.key !== 'ArrowUp' && event.key !== 'ArrowDown') return;
  event.preventDefault();
  if (active.position === active.history.length) active.draft = cmd.value;
  active.position = Math.max(0, Math.min(active.history.length,
      active.position + (event.key === 'ArrowUp' ? -1 : 1)));
  cmd.value = active.history[active.position] ?? active.draft;
  cmd.setSelectionRange(cmd.value.length, cmd.value.length);
};

// Host traffic never passes through /api/input, the model or the plugin cache.
const ownerRequired = new Error('Choose the current owner file to reconnect.');
async function pty(body, candidate = owner) {
  const key = loopback ? candidate : '';
  if (loopback && !key) throw ownerRequired;
  const response = await fetch('/api/pty', {
    method:'POST', headers:key ? {...headers, 'X-BluebookOS-Owner':key} : headers,
    body:JSON.stringify(body), keepalive:body.type === 'close',
    mode:'same-origin', cache:'no-store', redirect:'error'
  });
  if (loopback && response.status === 403) {
    // Ignore late failures from a session that predated a fresh owner file.
    if (owner === key) {
      rememberOwner('');
      byId('visitor-count').textContent = '';
    }
    throw ownerRequired;
  }
  if (!response.ok) {
    const detail = await response.json().catch(() => ({}));
    if (response.status === 410 && body.token)
      throw new Error('Session ended. Select Host to open a new terminal.');
    throw new Error(detail.error || response.statusText);
  }
  return response;
}

const ownerDialog = byId('owner'), ownerFile = byId('owner-file');
const chooseOwner = byId('choose-owner'), ownerError = byId('owner-error');
let afterOwner;
function verifyOwner(next) {
  if (!loopback || owner) return next();
  if (ownerDialog.open) return;
  afterOwner = {next};
  byId('owner-path').textContent = '~/.bluebookos/host-' + (location.port || 9601) + '.html';
  ownerError.textContent = expired ? 'Access expired. Choose the latest file from the server.' : '';
  chooseOwner.disabled = false;
  ownerDialog.showModal();
}
chooseOwner.onclick = () => ownerFile.click();
ownerDialog.onclose = () => {
  if (ownerDialog.open) return;
  if (afterOwner) focus();
  afterOwner = null;
};
ownerFile.onchange = async () => {
  const file = ownerFile.files[0];
  ownerFile.value = '';
  if (!file || !ownerDialog.open) return;
  const request = afterOwner;
  chooseOwner.disabled = true;
  ownerError.textContent = '';
  try {
    // Read as plain text. No HTML from the selected file enters the document.
    const text = file.size <= 65536 ? await file.text() : '';
    if (!ownerDialog.open || afterOwner !== request) return;
    const match = /#owner=([0-9a-f]{48})(?![0-9A-Za-z])/.exec(text);
    if (!match) {
      ownerError.textContent = 'Choose the BluebookOS owner file shown above.';
      return;
    }
    await pty({type:'visitors'}, match[1]);
    if (!ownerDialog.open || afterOwner !== request) return;
    rememberOwner(match[1]);
    afterOwner = null;
    ownerDialog.close();
    request.next();
  } catch (error) {
    ownerError.textContent = error === ownerRequired ?
      'This file has expired or belongs to a different server. Choose the latest file.' :
      'Could not verify the file. Check that BluebookOS is running and try again.';
  } finally {
    chooseOwner.disabled = false;
  }
};

function disconnect(tab, message = 'Host session ended') {
  clearProgress(tab);
  if (tab.opening) {
    tab.opening = null;
    tab.busy = false;
    update();
  }
  const host = tab.host;
  if (!host) return;
  tab.host = null;
  pty({type:'close', token:host.token}).catch(() => {});
  if (active === tab) {
    find.hidden = true;
    note(message);
  }
  host.dispose();
  update();
  if (active === tab) focus();
}
async function readHost(tab, host) {
  try {
    while (tab.host === host) {
      const response = await pty({type:'read', token:host.token});
      if (response.status === 204) continue;
      const bytes = new Uint8Array(await response.arrayBuffer());
      if (tab.host !== host) break;
      await new Promise(done => host.term.write(bytes, done));
    }
  } catch (error) {
    if (tab.host === host) disconnect(tab, error.message);
  }
}
function startHost(tab, token) {
  if (active === tab) closeSearch();
  const host = tab.host = screen(true);
  host.token = token;
  // Serialize input and resize events separately from the long polling reader.
  let tail = Promise.resolve();
  function send(event) {
    tail = tail.then(() => {
      if (tab.host === host) return pty({...event, token});
    }).catch(error => {
      if (tab.host === host) disconnect(tab, error.message);
    });
  }
  host.term.onData(data => {
    for (let i = 0; i < data.length;) {
      let end = Math.min(data.length, i + 8192);
      if (end < data.length && /[\uD800-\uDBFF]/.test(data[end - 1])) end--;
      send({type:'input', data:data.slice(i, end)});
      i = end;
    }
  });
  host.term.onBinary(data => send({type:'input', bytes:Array.from(data, c => c.charCodeAt(0))}));
  update();
  // A new xterm might already be 80×24 when the requested size changed.
  send({type:'resize', cols:host.term.cols, rows:host.term.rows});
  host.term.onResize(({cols,rows}) => send({type:'resize', cols, rows}));
  readHost(tab, host);
  if (active === tab) {
    note('Ctrl Shift D ends this host session');
    focus();
  }
}
async function openHost(tab) {
  const attempt = tab.opening = {};
  tab.busy = true;
  update();
  try {
    const {cols, rows} = tab.book.term;
    const opened = await pty({type:'open', cols, rows});
    const {token} = await opened.json();
    if (typeof token !== 'string' || !token)
      throw new Error('Reload the page and check that the web shell and daemon are from the same build.');
    // The tab may have closed or started another connection during the fetch.
    if (tab.opening !== attempt) {
      pty({type:'close', token}).catch(() => {});
      return;
    }
    startHost(tab, token);
  } catch (error) {
    if (tab.opening !== attempt) return;
    if (error === ownerRequired && tab === active) verifyOwner(confirmAccess);
    else print(tab.book.term, 'Host access failed. ' + error.message);
  } finally {
    if (tab.opening === attempt) {
      tab.opening = null;
      tab.busy = false;
      update();
      if (tab === active) focus();
    }
  }
}
function requestHost() {
  if (active.host) return disconnect(active);
  if (!canAttach) return note('Host access requires HTTPS or loopback.');
  if (active.busy) return;
  clearProgress(active);
  if (!loopback) return openHost(active);
  verifyOwner(confirmAccess);
}
function confirmAccess() {
  confirmHost.returnValue = '';
  confirmHost.showModal();
}
confirmHost.onclose = () => {
  if (confirmHost.returnValue === 'enable') openHost(active);
  else focus();
};
window.addEventListener('pagehide', () => {
  for (const tab of sessions) disconnect(tab);
});

let refreshing = false;
function showAccess() {
  const dialog = byId('access');
  if (!dialog.open) dialog.showModal();
  visitors();
}
async function visitors() {
  if (!owner || refreshing) return;
  refreshing = true;
  const list = byId('visitors');
  try {
    const data = await (await pty({type:'visitors'})).json();
    byId('visitor-count').textContent = data.visitors.length || '';
    if (!byId('access').open) return;
    list.replaceChildren();
    if (!data.visitors.length) list.textContent = 'No connected visitors.';
    for (const visitor of data.visitors) {
      const row = document.createElement('div');
      row.className = 'row';
      const label = document.createElement('span');
      label.className = 'grow';
      label.textContent = visitor.address;
      const button = document.createElement('button');
      button.textContent = 'Disconnect';
      button.onclick = async () => {
        button.disabled = true;
        try { await pty({type:'deny', id:visitor.id}); }
        catch (error) {
          if (error === ownerRequired) return recoverAccess();
          note(error.message);
        }
        visitors();
      };
      row.append(label, button);
      list.append(row);
    }
  } catch (error) {
    if (error === ownerRequired) recoverAccess();
    else list.textContent = 'LAN controls unavailable. ' + error.message;
  } finally {
    refreshing = false;
  }
}
function recoverAccess() {
  const dialog = byId('access');
  if (!dialog.open) return;
  dialog.close();
  verifyOwner(showAccess);
}
if (loopback) {
  byId('lan').hidden = false;
  byId('lan').onclick = () => verifyOwner(showAccess);
  visitors();
  setInterval(visitors, 3000);
}

function closeSearch() {
  if (find.hidden) return;
  find.hidden = true;
  view(active).search.clearDecorations();
  focus();
}
function match(previous = false, incremental = false) {
  const {search} = view(active);
  if (!query.value) {
    search.clearDecorations();
    byId('count').textContent = '';
    return;
  }
  const decorations = {matchBackground:'#644933', matchOverviewRuler:'#ffa94e',
    activeMatchBackground:'#943563', activeMatchColorOverviewRuler:'#ff469f'};
  if (previous) search.findPrevious(query.value, {decorations});
  else search.findNext(query.value, {decorations, incremental});
}
function search() {
  find.hidden = false;
  query.focus();
  query.select();
  match(false, true);
}
query.oninput = () => match(false, true);
query.onkeydown = event => {
  if (event.key === 'Escape') closeSearch();
  if (event.key === 'Enter') {
    event.preventDefault();
    match(event.shiftKey);
  }
};
find.onsubmit = event => { event.preventDefault(); match(); };
byId('prev').onclick = () => match(true);
byId('dismiss').onclick = closeSearch;

async function copy() {
  const {term} = view(active);
  const buffer = term.buffer.active;
  let text = term.getSelection() || cmd.value.slice(cmd.selectionStart, cmd.selectionEnd);
  if (!text) {
    const lines = [];
    for (let i = 0; i < term.rows; i++)
      lines.push(buffer.getLine(buffer.viewportY + i)?.translateToString(true) ?? '');
    text = lines.join('\n').trimEnd();
  }
  try {
    await navigator.clipboard.writeText(text);
    note('Copied to clipboard');
  } catch { note('Clipboard unavailable. Use the browser copy shortcut.'); }
  focus();
}
async function paste() {
  const target = view(active);
  try {
    const text = await navigator.clipboard.readText();
    if (target !== view(active)) return;
    if (active.host) target.term.paste(text);
    else if (!active.busy) cmd.setRangeText(text.replace(/[\r\n]+/g, ' '), cmd.selectionStart, cmd.selectionEnd, 'end');
  } catch { note('Clipboard unavailable. Use the browser paste shortcut.'); }
  focus();
}
function zoom(size) {
  fontSize = Math.max(10, Math.min(32, size));
  document.body.style.setProperty('--size', fontSize + 'px');
  byId('size').textContent = fontSize + ' px';
  byId('smaller').disabled = fontSize === 10;
  byId('larger').disabled = fontSize === 32;
  update();
  focus();
}
byId('new').onclick = newTab;
byId('toggle-files').onclick = () => { filesOpen = !filesOpen; update(); focus(); };
byId('up').onclick = () => fileCommand('cd ..');
byId('host').onclick = requestHost;
byId('copy').onclick = copy;
byId('paste').onclick = paste;
byId('search').onclick = search;
byId('clear').onclick = clear;
byId('smaller').onclick = () => zoom(fontSize - 1);
byId('larger').onclick = () => zoom(fontSize + 1);
byId('size').onclick = () => zoom(15);
byId('help').onclick = () => byId('guide').showModal();
byId('fullscreen').hidden = !document.fullscreenEnabled;
byId('fullscreen').onclick = async () => {
  try {
    if (document.fullscreenElement) await document.exitFullscreen();
    else await document.documentElement.requestFullscreen();
  } catch (error) { note(error.message); }
  focus();
};
document.onfullscreenchange = () => {
  byId('fullscreen').replaceChildren(icon(document.fullscreenElement ? 'collapse' : 'expand'));
};
document.querySelectorAll('[data-key]').forEach(button => {
  button.onclick = () => {
    active.host?.term.input(String.fromCharCode(Number(button.dataset.key)));
    focus();
  };
});
document.addEventListener('keydown', event => {
  if (!event.ctrlKey || !event.shiftKey || document.querySelector('dialog[open]')) return;
  const actions = {KeyF:search, KeyC:copy, KeyV:paste, KeyD:() => disconnect(active)};
  const action = actions[event.code];
  if (action) {
    event.preventDefault();
    event.stopPropagation();
    action();
  }
}, true);
newTab();
zoom(fontSize);
new ResizeObserver(fit).observe(stage);
mobile.onchange = () => { filesOpen = !mobile.matches; update(); };
const first = active;
fetch('/api/state').then(response => response.json()).then(data => {
  if (epoch !== undefined) return;
  applyState(data);
  update();
  if (sessions.includes(first)) {
    for (const message of data.history)
      print(first.book.term, (message.role === 'user' ? 'BluebookOS:$ ' : '') + message.content);
  }
}).catch(error => note('Server unavailable. ' + error.message));
})();
