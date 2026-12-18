'use strict';
/* 說明頁：內容由 C 提供（gui.c 的 help_json），簡易畫面也用同一份文字。 */

function post(o) { window.chrome.webview.postMessage(o); }

/* 一律用 textContent，不拼接 HTML */
function el(tag, text, cls) {
  var e = document.createElement(tag);
  if (text) e.textContent = text;
  if (cls) e.className = cls;
  return e;
}

function onData(m) {
  var main = document.getElementById('list');
  main.textContent = '';
  m.sections.forEach(function (s) {
    if (s.license) {
      var d = el('details');
      d.appendChild(el('summary', s.title));
      d.appendChild(el('pre', s.license, 'extra'));
      main.appendChild(d);
      return;
    }
    main.appendChild(el('h2', s.title));
    var ul = el('ul');
    s.lines.forEach(function (t) { ul.appendChild(el('li', t)); });
    main.appendChild(ul);
    if (s.open) {
      var b = el('button', '開啟資料資料夾');
      b.type = 'button';
      b.id = 'btn-open';
      b.addEventListener('click', function () { post({ type: 'open-data' }); });
      main.appendChild(b);
    }
  });
}

window.chrome.webview.addEventListener('message', function (e) { if (e.data.type === 'data') onData(e.data); });
post({ type: 'ready' });
