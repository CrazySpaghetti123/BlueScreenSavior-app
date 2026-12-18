'use strict';
/* 補登藍屏頁：只負責顯示與收集輸入。停止代碼清單、驗證、去重與存檔都由 C 核心處理（crashes.c）。 */

var S = { view: null, statuses: null, busy: false, writable: true, unwritable: '', draft: null, saving: false, delAsk: 0, dirty: false, notice: '' };

function post(o) { window.chrome.webview.postMessage(o); }
function $(id) { return document.getElementById(id); }

/* 一律用 textContent，不拼接 HTML */
function h(tag, attrs) {
  var e = document.createElement(tag);
  if (attrs) for (var k in attrs) {
    if (k === 'text') e.textContent = attrs[k];
    else if (k === 'cls') e.className = attrs[k];
    else if (k.slice(0, 2) === 'on') e.addEventListener(k.slice(2), attrs[k]);
    else e.setAttribute(k, attrs[k]);
  }
  for (var i = 2; i < arguments.length; i++) {
    var c = arguments[i];
    if (c == null || c === false) continue;
    e.appendChild(typeof c === 'string' ? document.createTextNode(c) : c);
  }
  return e;
}
function box(kind, title, items, extra) {
  var b = h('div', { cls: 'box ' + kind }, title ? h('div', { text: title }) : null);
  if (items && items.length) {
    var ul = h('ul');
    items.forEach(function (t) { ul.appendChild(h('li', { text: t })); });
    b.appendChild(ul);
  }
  if (extra) b.appendChild(extra);
  return b;
}
function showMsgs(nodes) {
  var m = $('msgs');
  m.textContent = '';
  if (S.view && !S.writable) m.appendChild(box('err', S.unwritable));
  if (S.view && S.view.status === 'invalid')
    m.appendChild(box('err', '補登紀錄有錯誤，為了不覆蓋你的檔案，這裡暫時無法補登或刪除。請用文字編輯器修正後重新載入：', S.view.errors,
      h('button', { type: 'button', text: '重新載入', onclick: function () { post({ type: 'reload' }); } })));
  nodes.forEach(function (n) { if (n) m.appendChild(n); });
}

function canEdit() { return S.view && S.view.status !== 'invalid' && S.writable && !S.saving; }
function update() {
  $('btn-next').disabled = !canEdit();
  $('state').textContent = S.saving ? '存檔中…' : S.busy ? '正在重新診斷…（完成前無法存檔）' : '';
  var ok = $('btn-save');
  if (ok) ok.disabled = !canEdit() || S.busy || !$('f-mine').checked;
  var del = $('btn-del-yes');
  if (del) del.disabled = !canEdit() || S.busy;
}

/* ---------- 表單 ---------- */
function source() { return $('f-photo').checked ? 'photo' : $('f-memory').checked ? 'memory' : ''; }
function draft() {
  var d = $('f-date').value, t = $('f-time').value;
  return { code: $('f-code').value, time: d && t ? d + 'T' + t : d, source: source(), reported_module: $('f-module').value };
}
function resetForm() {
  ['f-code', 'f-date', 'f-time', 'f-module'].forEach(function (id) { $(id).value = ''; });
  $('f-photo').checked = $('f-memory').checked = false;
  closeConfirm();
  onInput();
}
function closeConfirm() { S.draft = null; $('confirm').textContent = ''; }
function onInput() {
  if (S.draft) closeConfirm();   /* 內容改了：要重新確認 */
  var d = draft(), dirty = !!(d.code || d.time || d.source || d.reported_module || $('f-time').value);
  if (dirty !== S.dirty) { S.dirty = dirty; post({ type: 'dirty', dirty: dirty }); }
  update();
}

function row(label, value) { return h('tr', null, h('th', { text: label }), h('td', { text: value })); }
function details(c) {
  return h('table', { cls: 'vals' },
    row('停止代碼', c.code + '　' + (c.name || '（名稱不明）')),
    row('時間', c.time + (c.date_only ? '（只知道日期）' : '')),
    row('來源', c.source_label),
    c.reported_module ? row('失敗的項目', c.reported_module + '（只顯示，不計分）') : null);
}

function onCheck(m) {
  closeConfirm();
  if (m.status === 'invalid') {
    $('confirm').appendChild(box('err', '還不能補登，請修正：', m.errors));
    return;
  }
  S.draft = m.draft;
  $('confirm').appendChild(box('info', '請確認內容（還沒有存檔）：', null, h('div', null,
    details(m.item),
    h('p', null, h('label', null, h('input', { type: 'checkbox', id: 'f-mine', onchange: update }), ' 這是這台電腦的當機')),
    h('button', { type: 'button', id: 'btn-save', cls: 'primary', text: '確認補登', onclick: function () { save({ action: 'add', crash: S.draft }); } }), ' ',
    h('button', { type: 'button', id: 'btn-cancel', text: '取消', onclick: function () { closeConfirm(); update(); } }))));
  update();
  $('confirm').scrollIntoView({ block: 'center' });
}

/* ---------- 存檔 ---------- */
function save(req) {
  S.saving = true;
  req.base = S.view.hash;
  req.confirm = true;
  update();
  post({ type: 'save', req: req });
}
function onSave(m) {
  S.saving = false;
  if (m.status === 'ok') { if (m.action === 'add') resetForm(); return; }   /* C 接著送新的資料 */
  var nodes = [];
  if (m.status === 'busy') nodes.push(box('warn', '正在重新診斷，請等完成後再存檔。'));
  else if (m.status === 'conflict')
    nodes.push(box('err', m.err, null, h('button', { type: 'button', text: '重新載入', onclick: function () { post({ type: 'reload' }); } })));
  else nodes.push(box('err', m.err || '沒有存檔，檔案沒有任何改動。', m.errors));
  showMsgs(nodes);
  update();
}

/* ---------- 清單 ---------- */
var LABEL = { counted: '計入', duplicate: '重複，不計入', duplicate_user: '重複，不計入', conflict: '衝突，不計入', unused: '沒有使用' };
function card(c, i) {
  var st = S.statuses && S.statuses[i];
  var el = h('section', { cls: 'snap' }, h('header', null,
    h('span', { cls: 'num', text: '#' + c.index }),
    h('span', { cls: 'time', text: c.time + (c.date_only ? '（只知道日期）' : '') }),
    h('span', { cls: 'label', text: c.code + ' ' + (c.name || '（名稱不明）') }),
    h('span', { cls: 'badge st-' + (st ? st.status : 'none'), text: st ? LABEL[st.status] : S.busy ? '診斷中' : '尚未診斷' }),
    h('span', { cls: 'actions' }, h('button', { type: 'button', 'data-del': c.index, text: '刪除', onclick: function () { S.delAsk = c.index; render(); } }))));
  if (S.delAsk === c.index)
    el.appendChild(box('warn', '確定要刪除這一筆補登嗎？寫入前會先備份。', null, h('div', null,
      h('button', { type: 'button', cls: 'danger', id: 'btn-del-yes', text: '確定刪除', onclick: function () { save({ action: 'remove', index: c.index }); } }), ' ',
      h('button', { type: 'button', id: 'btn-del-no', text: '取消', onclick: function () { S.delAsk = 0; render(); } }))));
  el.appendChild(h('div', { text: '來源：' + c.source_label + (c.reported_module ? '　失敗的項目：' + c.reported_module + '（不計分）' : '') }));
  if (st && st.status !== 'counted') el.appendChild(h('div', { cls: 'event', text: st.text }));
  return el;
}
function render() {
  var list = $('list');
  list.textContent = '';
  var cs = S.view.crashes || [];
  if (!cs.length && S.view.status !== 'invalid') list.appendChild(h('p', { cls: 'muted', text: '還沒有補登。' }));
  cs.forEach(function (c, i) { list.appendChild(card(c, i)); });
  update();
}

function onData(m) {
  S.view = m.view;
  S.statuses = m.statuses;
  S.writable = m.writable;
  S.unwritable = m.unwritable || '';
  S.busy = m.busy;
  S.saving = false;
  S.delAsk = 0;
  $('path').textContent = '檔案：' + m.path + (m.view.exists ? '' : '（尚未建立）');
  $('f-date').max = m.view.now.slice(0, 10);
  if (!$('codes').firstChild)
    m.codes.forEach(function (c) { $('codes').appendChild(h('option', { value: c.name, label: c.code })); });
  if (!m.updated) S.notice = m.notice || '';
  showMsgs([S.notice ? box('ok', S.notice) : null, m.updated ? box('info', m.updated) : null]);
  render();
}

window.chrome.webview.addEventListener('message', function (e) {
  var m = e.data;
  if (m.type === 'data') onData(m);
  else if (m.type === 'check') onCheck(m);
  else if (m.type === 'save') onSave(m);
  else if (m.type === 'busy') { S.busy = m.busy; if (S.view) render(); }
});
['f-code', 'f-date', 'f-time', 'f-module', 'f-photo', 'f-memory'].forEach(function (id) {
  $(id).addEventListener('input', onInput);
});
$('btn-next').addEventListener('click', function () { post({ type: 'check', draft: draft() }); });
update();
post({ type: 'ready' });
