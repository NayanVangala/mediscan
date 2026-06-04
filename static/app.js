'use strict';

const ws = new WebSocket(`ws://${location.host}`);

/* ── DOM refs ────────────────────────────────────────────────────── */
const stateDot      = document.getElementById('state-dot');
const stateText     = document.getElementById('state-text');
const scanBtn       = document.getElementById('scan-btn');
const againBtn      = document.getElementById('again-btn');
const stopBtn       = document.getElementById('stop-btn');
const emptyState    = document.getElementById('empty-state');
const cards         = document.getElementById('cards');
const errorBanner   = document.getElementById('error-banner');
const errorText     = document.getElementById('error-text');
const ttsRateSlider = document.getElementById('tts-rate');
const rateVal       = document.getElementById('rate-val');
const scanBar       = document.getElementById('scanning-bar');
const scanHint      = document.getElementById('scan-hint');
const historyList   = document.getElementById('history-list');
const cameraSelect  = document.getElementById('camera-select');

/* ── session scan history ───────────────────────────────────────── */
const history = [];

function addToHistory(name, time) {
  history.unshift({ name, time });
  if (history.length > 8) history.pop();
  renderHistory();
}

function renderHistory() {
  historyList.innerHTML = '';
  if (history.length === 0) {
    historyList.innerHTML = '<li class="history-empty">No scans yet</li>';
    return;
  }
  history.forEach(item => {
    const li = document.createElement('li');
    li.className = 'history-item';
    li.innerHTML = `<div class="history-item-name">${esc(item.name)}</div>
                    <div class="history-item-time">${item.time}</div>`;
    historyList.appendChild(li);
  });
}

/* ── WS connection ───────────────────────────────────────────────── */
ws.onopen  = () => console.log('[ws] connected');
ws.onclose = () => setStateUI('Disconnected', 'idle');

ws.onmessage = ({ data }) => {
  const msg = JSON.parse(data);
  switch (msg.type) {
    case 'state_change':  handleState(msg.state);   break;
    case 'scan_result':   renderResult(msg);         break;
    case 'scan_error':    showError(msg.message);    break;
    case 'tts_word':      highlightWord(msg.index);  break;
    case 'reading_done':  onDone();                  break;
    case 'tts_rate':      syncRate(msg.rate);        break;
  }
};

function send(obj) {
  if (ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify(obj));
}

/* ── state machine ───────────────────────────────────────────────── */
const STATE_DOT = {
  'Idle':        'idle',
  'Scanning':    'scanning',
  'Looking Up':  'looking',
  'Ready':       'ready',
  'Speaking':    'speaking',
  'Disconnected':'idle',
};

function setStateUI(label, dotClass) {
  stateText.textContent = label;
  stateDot.className = 'state-dot ' + dotClass;
}

function handleState(state) {
  setStateUI(state, STATE_DOT[state] || 'idle');
  const busy = !['Idle','Ready'].includes(state);
  scanBtn.disabled  = busy;
  stopBtn.disabled  = state !== 'Speaking';
  againBtn.disabled = state !== 'Ready';

  /* scanning sweep bar */
  if (state === 'Scanning') {
    const h = document.querySelector('.feed-container').clientHeight;
    scanBar.style.setProperty('--feed-h', h + 'px');
    scanBar.classList.add('active');
    scanHint.textContent = 'Scanning…';
  } else if (state === 'Looking Up') {
    scanBar.classList.remove('active');
    scanHint.textContent = 'Looking up drug info…';
  } else {
    scanBar.classList.remove('active');
    scanHint.textContent = 'Hold label inside the frame';
  }
}

/* ── render result ───────────────────────────────────────────────── */
let lastMsg = null;

function renderResult(msg) {
  lastMsg = msg;
  hideError();
  emptyState.hidden = true;
  cards.hidden = false;

  const name = msg.fda_brand || msg.drug_name || 'Unknown';
  const gen  = msg.fda_generic || msg.generic_name || '';

  /* drug header */
  document.getElementById('drug-name').textContent    = name;
  document.getElementById('drug-generic').textContent = (gen && gen !== name) ? gen : '';
  const badge = document.getElementById('fda-badge');
  badge.hidden = !msg.fda_found;

  /* confidence */
  const cWrap = document.getElementById('confidence-wrap');
  const cFill = document.getElementById('confidence-fill');
  if (msg.confidence > 0) {
    cWrap.hidden = false;
    cFill.style.width = Math.round(msg.confidence * 100) + '%';
    const col = msg.confidence > .7 ? 'var(--success)' : msg.confidence > .4 ? 'var(--warn)' : 'var(--danger)';
    cFill.style.background = col;
  } else {
    cWrap.hidden = true;
  }

  /* dosage */
  const dosAmt = msg.dosage_amount || '';
  const dosIns = msg.fda_dosage || msg.dosage_instructions || '';
  document.getElementById('dosage-amount').textContent       = dosAmt || (dosIns ? '' : '—');
  document.getElementById('dosage-instructions').textContent = dosIns;

  /* expiry */
  const exCard   = document.getElementById('expiry-card');
  const exDate   = document.getElementById('expiry-date');
  const exStatus = document.getElementById('expiry-status');
  const exIcon   = document.getElementById('expiry-icon');
  exCard.classList.remove('ok', 'expired');
  if (msg.expiry_date) {
    exDate.textContent = msg.expiry_date;
    if (msg.is_expired) {
      exCard.classList.add('expired');
      exStatus.textContent = 'EXPIRED — Do not use';
      exIcon.textContent   = '🚫';
    } else {
      exCard.classList.add('ok');
      exStatus.textContent = 'Valid';
      exIcon.textContent   = '✅';
    }
  } else {
    exDate.textContent   = 'Not found';
    exStatus.textContent = '';
    exIcon.textContent   = '📅';
  }

  /* purpose */
  const purpCard = document.getElementById('purpose-card');
  const purpText = document.getElementById('purpose-text');
  const purp = msg.fda_purpose || msg.fda_indication || '';
  if (purp) {
    purpText.textContent = purp;
    purpCard.hidden = false;
  } else {
    purpCard.hidden = true;
  }

  /* warnings */
  const wCard = document.getElementById('warnings-card');
  const wList = document.getElementById('warnings-list');
  const allW  = [...(msg.warnings || []), ...(msg.fda_warnings || [])].filter(Boolean);
  wList.innerHTML = '';
  if (allW.length === 0) {
    wCard.classList.remove('has-warnings');
    wList.innerHTML = '<li class="no-warn">No warnings found on label</li>';
  } else {
    wCard.classList.add('has-warnings');
    allW.slice(0, 6).forEach(w => {
      const li = document.createElement('li');
      li.textContent = w;
      wList.appendChild(li);
    });
  }

  /* spoken text */
  const spokenEl = document.getElementById('spoken-text');
  spokenEl.innerHTML = '';
  const spoken = buildSpoken(msg);
  spoken.trim().split(/\s+/).forEach((word, i) => {
    const sp = document.createElement('span');
    sp.className = 'word';
    sp.dataset.idx = i;
    sp.textContent = word + ' ';
    spokenEl.appendChild(sp);
  });

  /* scan history */
  const timeStr = new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  addToHistory(name, timeStr);
}

function buildSpoken(msg) {
  const parts = [];
  const name = msg.fda_brand || msg.drug_name || '';
  if (name) parts.push(`This is ${name}.`);
  const gen = msg.fda_generic || msg.generic_name || '';
  if (gen && gen !== name) parts.push(`Also known as ${gen}.`);
  const purp = msg.fda_purpose || msg.fda_indication || '';
  if (purp) parts.push(purp);
  const dos = msg.fda_dosage || msg.dosage_instructions || msg.dosage_amount || '';
  if (dos) parts.push(dos);
  const allW = [...(msg.warnings || []), ...(msg.fda_warnings || [])];
  allW.slice(0, 2).forEach(w => parts.push(w));
  if (msg.expiry_date)
    parts.push(msg.is_expired
      ? `Warning: This medication expired in ${msg.expiry_date}. Do not use.`
      : `Expires ${msg.expiry_date}.`);
  return parts.join(' ');
}

/* ── word highlighting ───────────────────────────────────────────── */
let lastHL = -1;

function highlightWord(idx) {
  const spans = document.querySelectorAll('.word');
  if (lastHL >= 0 && lastHL < spans.length) spans[lastHL].classList.remove('active');
  if (idx < spans.length) {
    spans[idx].classList.add('active');
    spans[idx].scrollIntoView({ block: 'nearest', behavior: 'smooth' });
  }
  lastHL = idx;
}

function onDone() {
  document.querySelectorAll('.word.active').forEach(el => el.classList.remove('active'));
  lastHL = -1;
}

/* ── error ───────────────────────────────────────────────────────── */
function showError(msg) {
  errorText.textContent = msg;
  errorBanner.hidden = false;
  setTimeout(hideError, 6000);
}
function hideError() { errorBanner.hidden = true; }

/* ── controls ────────────────────────────────────────────────────── */
scanBtn.addEventListener('click', () => send({ type: 'scan_trigger' }));
againBtn.addEventListener('click', () => send({ type: 'retrigger' }));
stopBtn.addEventListener('click', () => send({ type: 'tts_control', action: 'stop' }));

ttsRateSlider.addEventListener('input', () => {
  const r = parseInt(ttsRateSlider.value, 10);
  rateVal.textContent = r;
  send({ type: 'set_tts_rate', rate: r });
});

function syncRate(r) { ttsRateSlider.value = r; rateVal.textContent = r; }

cameraSelect.addEventListener('change', () => {
  send({ type: 'set_camera', index: parseInt(cameraSelect.value, 10) });
});

/* ── camera feed auto-reconnect ──────────────────────────────────── */
const feedImg = document.getElementById('feed');
feedImg.addEventListener('error', () => {
  setTimeout(() => { feedImg.src = '/video_feed?' + Date.now(); }, 2000);
});

/* ── helpers ─────────────────────────────────────────────────────── */
function esc(s) {
  return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');
}
