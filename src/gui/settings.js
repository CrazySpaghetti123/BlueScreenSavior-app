'use strict';
/* 設定紀錄頁：顯示與收集輸入。欄位清單、驗證、差異、存檔都由 C 核心處理（settings_edit.c）。
 * 頁面與 C 之間只用 JSON 訊息：chrome.webview.postMessage ↔ PostWebMessageAsJson。 */

var S = {
  fields: null,      /* 核心的欄位定義 */
  view: null,        /* 目前檔案的檢視資料 */
  rows: [],          /* 頁面上的工作副本（依顯示順序；編號 #N 就是驗證訊息中的「第 N 筆快照」） */
  dirty: false,
  busy: false,
  writable: true,
  saving: false,
  delAsk: -1,        /* 正在詢問是否刪除的列 */
  checkSeq: 0,
  checkTimer: 0,
  notice: null       /* {kind, html 以 DOM 建立的節點} */
};

function post(o) { window.chrome.webview.postMessage(o); }

/* ---------- DOM 小工具（一律用 textContent，不拼接 HTML） ---------- */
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
function $(id) { return document.getElementById(id); }

/* ---------- 訊息區 ---------- */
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
  if (S.view && !S.writable) m.appendChild(box('err', S.unwritable));   /* 常駐：無法寫入時一直顯示 */
  nodes.forEach(function (n) { if (n) m.appendChild(n); });
}

/* ---------- 狀態與按鈕 ---------- */
function diskOk() { return S.view && S.view.status !== 'invalid'; }
function updateButtons() {
  $('btn-add').disabled = !diskOk() || S.saving;
  $('btn-save').disabled = !diskOk() || !S.writable || !S.dirty || S.busy || S.saving;
  $('btn-discard').disabled = S.saving;
  var st = $('state');
  st.className = S.dirty ? 'dirty' : '';
  st.textContent = S.saving ? '存檔中…' : S.busy ? '正在重新診斷…（完成前無法存檔）' :
                   S.dirty ? '有未存檔的變更' : '沒有未存檔的變更';
}
function setDirty(d) {
  if (S.dirty !== d) { S.dirty = d; post({ type: 'dirty', dirty: d }); }
  updateButtons();
}

/* ---------- 資料 ---------- */
function fieldsOf(g) { return S.fields.fields.filter(function (f) { return f.group === g; }); }

function rowFromSnap(s) {
  return { extra_src: s.src, applied_at: s.applied_at, date_precision: s.date_precision, event: s.event, label: s.label, note: s.note, bios_version: s.bios_version,
           values: JSON.parse(JSON.stringify(s.values)), extra_text: s.extra_text, diff: s.diff, dirs: s.dirs,
           first: s.first, isNew: false, editing: false };
}

function request(confirm) {
  return {
    base: S.view.hash, confirm: !!confirm,
    snapshots: S.rows.map(function (r) {
      return { extra_src: r.extra_src, applied_at: r.applied_at, date_precision: r.date_precision, event: r.event, label: r.label, note: r.note,
               bios_version: r.bios_version, values: r.values };
    })
  };
}

/* ---------- 畫面 ---------- */
function diffNode(r, i) {
  var d = h('div', { cls: 'diff', id: 'diff-' + i });
  fillDiff(d, r);
  return d;
}
function fillDiff(d, r) {
  d.textContent = '';
  if (r.first) { d.appendChild(document.createTextNode('第一筆紀錄')); return; }
  if (r.diff === undefined) { d.appendChild(document.createTextNode('和上一筆的差異：（修正錯誤後顯示）')); return; }
  if (!r.diff) { d.appendChild(document.createTextNode('和上一筆相比：記錄的欄位都相同')); return; }
  d.appendChild(document.createTextNode('和上一筆相比：'));
  d.appendChild(h('b', { text: r.diff }));
  var dirs = [];
  for (var g in (r.dirs || {})) dirs.push(g + '：' + r.dirs[g]);
  if (dirs.length) d.appendChild(document.createTextNode('（' + dirs.join('、') + '）'));
}

function valueTable(r) {
  var wrap = h('div');
  S.fields.groups.forEach(function (g) {
    var t = h('table', { cls: 'vals' }), n = 0;
    fieldsOf(g.key).forEach(function (f) {
      var v = r.values[f.id];
      if (v === undefined || v === '') return;
      t.appendChild(h('tr', null, h('th', { text: f.label }), h('td', { text: v })));
      n++;
    });
    wrap.appendChild(h('div', { cls: 'group' }, g.label, n ? null : h('span', { cls: 'muted', text: '　（沒有記錄）' })));
    if (n) wrap.appendChild(t);
  });
  return wrap;
}

function onEdit(i, key, isValue) {
  return function (ev) {
    var r = S.rows[i];
    if (isValue) r.values[key] = ev.target.value;
    else r[key] = ev.target.value;
    if (key === 'cpu.co_all_core') askCo(i);
    setDirty(true);
    if (key === 'label' || key === 'applied_at') {
      var hd = $('snap-' + i).querySelector(key === 'label' ? '.label' : '.time');
      if (hd) hd.textContent = key === 'label' ? (r.label || '（未命名）') : dateText(r);
    }
    scheduleCheck();
  };
}

function dateText(r) {
  return r.applied_at + (r.date_precision === 'month' && /^\d{4}-\d{2}$/.test(r.applied_at) ? '（確切日期不確定）' : '');
}

/* 「只記到月份」：勾選時日期改成 YYYY-MM；取消時還原勾選前的日期，沒有的話留給使用者填，不自動補 01 */
function onMonth(i) {
  return function (ev) {
    var r = S.rows[i];
    if (ev.target.checked) {
      r.before = { at: r.applied_at, prec: r.date_precision };
      r.date_precision = 'month';
      if (/^\d{4}-\d{2}-\d{2}/.test(r.applied_at)) r.applied_at = r.applied_at.slice(0, 7);
    } else {
      r.date_precision = r.before ? r.before.prec : '';
      if (r.before) r.applied_at = r.before.at;
      r.before = null;
    }
    setDirty(true);
    document.querySelector('[data-row="' + i + '"][data-id="applied_at"]').value = r.applied_at;
    $('snap-' + i).querySelector('.time').textContent = dateText(r);
    scheduleCheck();
  };
}
function monthBox(r, i) {
  var c = h('input', { type: 'checkbox', 'data-row': i, 'data-id': 'month', onchange: onMonth(i) });
  c.checked = r.date_precision === 'month';
  return c;
}

/* 事件：值與顯示名稱由核心提供 */
function eventLabel(v) {
  var e = S.fields.events.filter(function (x) { return x.value === v; })[0];
  return e ? e.label : v;
}
function eventHint(v) {
  return v === 'bios_update_reset' ? 'BIOS 更新重置通常會清掉超頻設定，請逐項確認下面的值' : '選填';
}
function eventSelect(r, i) {
  var sel = h('select', { 'data-row': i, 'data-id': 'event', onchange: function (ev) {
    S.rows[i].event = ev.target.value;
    $('evhint-' + i).textContent = eventHint(ev.target.value);
    setDirty(true);
    scheduleCheck();
  } }, h('option', { value: '', text: '無' }));
  S.fields.events.forEach(function (e) { sel.appendChild(h('option', { value: e.value, text: e.label })); });
  sel.value = r.event || '';
  return sel;
}

function inputFor(f, r, i) {
  var v = r.values[f.id] === undefined ? '' : r.values[f.id];
  var attrs = { 'data-row': i, 'data-id': f.id, oninput: onEdit(i, f.id, true), onchange: onEdit(i, f.id, true) };
  if (f.kind === 'bool' || f.kind === 'enum') {
    var opts = f.kind === 'bool' ? ['on', 'off'] : f.enum;
    var sel = h('select', attrs, h('option', { value: '', text: '（不知道）' }));
    opts.forEach(function (o) { sel.appendChild(h('option', { value: o, text: o })); });
    if (v && opts.indexOf(v) < 0) sel.appendChild(h('option', { value: v, text: v }));
    sel.value = v;
    return sel;
  }
  attrs.type = 'text';
  attrs.value = v;
  attrs.placeholder = '不知道請留空';
  if (f.kind === 'int_list') {   /* 每核心 CO：下方即時顯示摘要（由核心計算） */
    attrs.placeholder = '核心 0 起，逗號分隔，例如 -25,-20,?';
    attrs.oninput = attrs.onchange = function (ev) { onEdit(i, f.id, true)(ev); askCo(i); };
    return h('div', { cls: 'colist' }, h('input', attrs), h('div', { cls: 'cosum', id: 'cosum-' + i }));
  }
  return h('input', attrs);
}

/* 每核心 CO 的即時摘要：文字送到核心解析，頁面不另寫一份規則 */
function askCo(i) {
  post({ type: 'co', row: i, text: S.rows[i].values['cpu.co_per_core'] || '' });
}
function onCo(m) {
  var d = $('cosum-' + m.row), r = S.rows[m.row];
  if (!d || !r) return;
  var both = m.state !== 'empty' && (r.values['cpu.co_all_core'] || '').trim() !== '';
  d.className = 'cosum' + (both || m.state === 'error' ? ' bad' : '');
  d.textContent = m.text + (both ? (m.text ? '。' : '') + '全核 co_all_core 也有值：兩者只能擇一，請清空其中一欄' : '');
}

function editForm(r, i) {
  var form = h('div');
  form.appendChild(h('div', { cls: 'grid' },
    h('label', { text: '套用時間 applied_at' }),
    h('input', { type: 'text', value: r.applied_at, 'data-row': i, 'data-id': 'applied_at', oninput: onEdit(i, 'applied_at') }),
    h('span', { cls: 'hint' }, h('label', { cls: 'month' }, monthBox(r, i), ' 只記到月份'),
      '　例如 2026-10-15 或 2026-10-15T21:30；勾選時填 2026-09'),
    h('label', { text: '事件 event' }),
    eventSelect(r, i),
    h('span', { cls: 'hint', id: 'evhint-' + i, text: eventHint(r.event) }),
    h('label', { text: '名稱 label' }),
    h('input', { type: 'text', value: r.label, 'data-row': i, 'data-id': 'label', oninput: onEdit(i, 'label') }),
    h('span', { cls: 'hint', text: '可用中文' })));
  S.fields.groups.forEach(function (g) {
    var grid = h('div', { cls: 'grid' });
    fieldsOf(g.key).forEach(function (f) {
      var hint = [];
      if (f.range) hint.push('常見範圍 ' + f.range);
      if (f.auto) hint.push('可填 auto');
      if (f.kind === 'int_list') hint.push('不知道的核心填 ?');
      grid.appendChild(h('label', { text: f.label }));
      grid.appendChild(inputFor(f, r, i));
      grid.appendChild(h('span', { cls: 'hint', text: hint.join('，') }));
    });
    form.appendChild(h('fieldset', null, h('legend', { text: g.label }), grid));
  });
  form.appendChild(h('div', { cls: 'grid' },
    h('label', { text: 'BIOS 版本 bios_version' }),
    h('input', { type: 'text', value: r.bios_version, 'data-row': i, 'data-id': 'bios_version', oninput: onEdit(i, 'bios_version') }),
    h('span', { cls: 'hint', text: '選填' })));
  form.appendChild(h('div', null, h('label', { text: '備註 note（選填，可用中文）' })));
  form.appendChild(h('textarea', { 'data-row': i, 'data-id': 'note', oninput: onEdit(i, 'note') }, r.note || ''));
  return form;
}

function card(r, i) {
  var c = h('section', { cls: 'snap' + (r.isNew ? ' new' : '') + (r.editing ? ' editing' : ''), id: 'snap-' + i });
  c.appendChild(h('header', null,
    h('span', { cls: 'num', text: '#' + (i + 1) }),
    h('span', { cls: 'time', text: dateText(r) }),
    h('span', { cls: 'label', text: r.label || '（未命名）' }),
    r.isNew ? h('span', { cls: 'badge', text: '新增，尚未存檔' }) : null,
    h('span', { cls: 'actions' },
      h('button', { type: 'button', 'data-act': 'edit', 'data-row': i, text: r.editing ? '收合' : '修改',
                    onclick: function () { r.editing = !r.editing; render(); } }),
      h('button', { type: 'button', 'data-act': 'del', 'data-row': i, text: '刪除',
                    onclick: function () {
                      S.delAsk = i;
                      render();
                      var y = $('btn-del-yes');
                      if (y) y.scrollIntoView({ block: 'center' });   /* 確認框在卡片頂端：捲到看得見的位置 */
                    } }))));
  if (S.delAsk === i) {
    c.appendChild(box('warn', '確定要刪除 #' + (i + 1) + '「' + (r.label || '未命名') + '」嗎？按「存檔」後才會寫入檔案（存檔前會先備份）。', null,
      h('div', { cls: 'confirm-del' },
        h('button', { type: 'button', cls: 'danger', id: 'btn-del-yes', text: '確定刪除',
                      onclick: function () { S.rows.splice(i, 1); S.delAsk = -1; setDirty(true); render(); scheduleCheck(); } }),
        ' ',
        h('button', { type: 'button', id: 'btn-del-no', text: '取消', onclick: function () { S.delAsk = -1; render(); } }))));
  }
  c.appendChild(diffNode(r, i));
  if (r.editing) {
    c.appendChild(editForm(r, i));
  } else {
    if (r.event) c.appendChild(h('div', { cls: 'event', text: '事件：' + eventLabel(r.event) }));
    c.appendChild(valueTable(r));
    if (r.bios_version) c.appendChild(h('div', { cls: 'bios', text: 'BIOS 版本：' + r.bios_version }));
    if (r.note) c.appendChild(h('div', { cls: 'note', text: '備註：' + r.note }));
  }
  if (r.extra_text) {
    c.appendChild(h('div', { cls: 'muted', text: 'extra（原始資料，唯讀；存檔時原樣保留' + (r.isNew ? '，沿用上一筆' : '') + '）' }));
    c.appendChild(h('pre', { cls: 'extra', text: r.extra_text }));
  }
  return c;
}

function render() {
  var list = $('list');
  list.textContent = '';
  if (!S.view) return;
  if (S.view.status === 'invalid') {
    list.appendChild(box('err', '設定紀錄有錯誤，為了不覆蓋你的檔案，這裡暫時無法編輯或存檔：', S.view.errors));
    list.appendChild(h('p', { text: '請用文字編輯器修正上面的檔案後，按「放棄變更並重新載入」。' }));
  } else if (!S.rows.length) {
    list.appendChild(box('info', S.view.exists ? '檔案中沒有任何快照。' :
      '還沒有設定紀錄。按「新增快照」記下目前的 BIOS／超頻設定，存檔時會建立這個檔案。'));
  }
  S.rows.forEach(function (r, i) { list.appendChild(card(r, i)); if (r.editing) askCo(i); });
  updateButtons();
}

/* ---------- 即時檢查（不寫入） ---------- */
function scheduleCheck() {
  clearTimeout(S.checkTimer);
  S.checkTimer = setTimeout(function () {
    S.checkSeq++;
    post({ type: 'check', seq: S.checkSeq, req: request(false) });
  }, 350);
}

function onCheck(m) {
  if (m.seq !== S.checkSeq || S.saving) return;
  S.rows.forEach(function (r) { r.diff = undefined; r.dirs = null; r.first = false; });
  (m.preview || []).forEach(function (p) {
    var r = S.rows[p.row - 1];
    if (!r) return;
    r.diff = p.diff; r.dirs = p.dirs; r.first = p.first;
  });
  S.rows.forEach(function (r, i) { var d = $('diff-' + i); if (d) fillDiff(d, r); });
  var nodes = [];
  if (m.status === 'invalid') nodes.push(box('err', '有格式錯誤，修正前無法存檔：', m.errors));
  else if (m.status === 'conflict' || m.status === 'disk_invalid') nodes.push(box('err', m.err || '目前的檔案無法編輯', m.errors));
  if (m.warnings && m.warnings.length) nodes.push(box('warn', '提醒（可以存檔，存檔時會再請你確認）：', m.warnings));
  showMsgs(nodes);
}

/* ---------- 存檔 ---------- */
function save(confirm) {
  if ($('btn-save').disabled && !confirm) return;
  clearTimeout(S.checkTimer);
  S.checkSeq++;            /* 之後收到的舊檢查結果一律忽略 */
  S.saving = true;
  updateButtons();
  post({ type: 'save', req: request(confirm) });
}

function onSave(m) {
  S.saving = false;
  var nodes = [];
  if (m.status === 'ok') return;   /* C 接著送新的資料與存檔結果 */
  if (m.status === 'invalid') nodes.push(box('err', '沒有存檔：有格式錯誤，請修正下列欄位。檔案沒有任何改動。', m.errors));
  else if (m.status === 'need_confirm') {
    nodes.push(box('warn', '下列數值超出常見範圍或彼此矛盾。確定沒有打錯的話，可以照樣存檔：', m.warnings,
      h('div', null, h('button', { type: 'button', id: 'btn-confirm', cls: 'primary', text: '確認並存檔', onclick: function () { save(true); } }),
        ' ', h('span', { cls: 'muted', text: '（存檔前會先備份）' }))));
  } else if (m.status === 'busy') nodes.push(box('warn', '正在重新診斷，請等完成後再存檔。'));
  else if (m.status === 'conflict')
    nodes.push(box('err', m.err, null, h('button', { type: 'button', text: '重新載入', onclick: function () { post({ type: 'reload' }); } })));
  else nodes.push(box('err', m.err || '沒有存檔', m.errors));
  showMsgs(nodes);
  updateButtons();
}

/* ---------- 來自 C 的訊息 ---------- */
function onData(m) {
  S.fields = m.fields;
  S.view = m.view;
  S.writable = m.writable;
  S.unwritable = m.unwritable || '';
  S.busy = m.busy;
  S.saving = false;
  S.delAsk = -1;
  S.rows = (m.view.snapshots || []).map(rowFromSnap);
  $('path').textContent = '檔案：' + m.path + (m.exists ? '' : '（尚未建立）');
  var nodes = [];
  if (m.notice) nodes.push(box('ok', m.notice));
  if (m.view.status === 'ok' && m.view.warnings.length) nodes.push(box('warn', '目前檔案的提醒：', m.view.warnings));
  showMsgs(nodes);
  S.dirty = true;
  setDirty(false);
  render();
}

function addSnapshot() {
  var last = S.rows.length ? S.rows[S.rows.length - 1] : null;
  var r = { extra_src: last ? last.extra_src : 0, applied_at: S.view.now, date_precision: '', event: '', label: '', note: '',
            bios_version: last ? last.bios_version : '', values: last ? JSON.parse(JSON.stringify(last.values)) : {},
            extra_text: last ? last.extra_text : '', diff: '', dirs: null, first: !last, isNew: true, editing: true };
  S.rows.push(r);
  setDirty(true);
  render();
  var c = $('snap-' + (S.rows.length - 1));
  if (c) c.scrollIntoView({ block: 'start' });
  scheduleCheck();
}

window.chrome.webview.addEventListener('message', function (e) {
  var m = e.data;
  if (m.type === 'data') onData(m);
  else if (m.type === 'check') onCheck(m);
  else if (m.type === 'co') onCo(m);
  else if (m.type === 'save') onSave(m);
  else if (m.type === 'busy') {
    S.busy = m.busy;
    updateButtons();
    if (m.text) $('msgs').appendChild(box('info', m.text));
  }
});
$('btn-add').addEventListener('click', addSnapshot);
$('btn-save').addEventListener('click', function () { save(false); });
$('btn-discard').addEventListener('click', function () { post({ type: 'reload' }); });
updateButtons();
post({ type: 'ready' });
