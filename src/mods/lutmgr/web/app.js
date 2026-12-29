(function () {
  'use strict';

  var $ = function (id) { return document.getElementById(id); };
  var LS_BASE = 'lutweb.base';
  var LS_TOKEN = 'lutweb.token';
  var state = { base: '', token: '', packs: [], info: null, active: '' };

  function trimBase(s) {
    s = (s || '').trim();
    while (s.length > 0 && s.charAt(s.length - 1) === '/')
      s = s.slice(0, -1);
    return s;
  }

  function isFileMode() { return location.protocol === 'file:'; }

  function showNotice(msg, kind) {
    var el = $('notice');
    if (!msg) { el.className = 'notice hidden'; el.textContent = ''; return; }
    el.className = 'notice ' + (kind || '');
    el.textContent = msg;
  }

  function showConnHint(msg) {
    var el = $('connHint');
    if (!msg) { el.className = 'card hidden'; el.textContent = ''; return; }
    el.className = 'card';
    el.textContent = msg;
  }

  function setInfoText(s) { $('info').textContent = s; }

  function api(method, path, opts) {
    opts = opts || {};
    var headers = opts.headers || {};
    if (state.token) headers['X-Cam-Token'] = state.token;
    return fetch(state.base + path, {
      method: method,
      headers: headers,
      body: opts.body,
      cache: 'no-store'
    }).then(function (resp) {
      return resp.text().then(function (text) {
        var data = null;
        try { data = text ? JSON.parse(text) : null; } catch (e) { data = null; }
        if (resp.status === 401) {
          throw { status: 401, code: 'bad_token',
                  message: (data && data.message) || '口令错误或已失效' };
        }
        if (!resp.ok || !data || data.ok === false) {
          throw { status: resp.status,
                  code: (data && data.error) || 'http_' + resp.status,
                  message: (data && data.message) || ('请求失败 (' + resp.status + ')') };
        }
        return data;
      });
    });
  }

  function errText(e) {
    if (!e) return '未知错误';
    if (e.code === 'bad_token')
      return '口令错误或已失效：请查看相机屏「网页」页的口令（多次失败会短暂锁定）';
    if (e.code === 'sd_not_mounted') return 'SD 卡未挂载：请检查相机 SD 卡';
    if (e.code === 'not_found') return '未找到：' + (e.message || '资源不存在');
    if (e.code === 'exists') return 'SD 上已存在同名包，需要确认覆盖';
    if (e.code === 'too_many') return 'SD 包数量已达上限（18）';
    if (e.code === 'bad_pack') return '包校验失败：' + (e.message || 'invalid');
    if (e.code === 'too_large') return '文件超过 64 KB 上限';
    if (e.code === 'sd_io') return 'SD 读写错误：' + (e.message || 'I/O error');
    if (e.code === 'unsupported') return '相机不支持该请求：' + (e.message || '');
    if (e.code === 'bad_name') return '包名不合法：' + (e.message || '');
    if (e.message) return e.message;
    return '请求失败' + (e.status ? ' (' + e.status + ')' : '');
  }

  function fmtSize(n) {
    if (typeof n !== 'number') return '-';
    if (n < 1024) return n + ' B';
    return (n / 1024).toFixed(1) + ' KB';
  }

  function makeEl(tag, cls, text) {
    var el = document.createElement(tag);
    if (cls) el.className = cls;
    if (text !== undefined && text !== null) el.textContent = String(text);
    return el;
  }

  function loadInfo() {
    return api('GET', '/api/v1/info').then(function (d) {
      state.info = d;
      setInfoText('SD ' + (d.sd_mounted ? '已挂载' : '未挂载') +
        ' · 端口 ' + d.port + ' · 目录 ' + d.dir +
        ' · 网页资源 ' + (d.web_assets ? '完整' : '缺失'));
      var hints = [];
      if (!d.sd_mounted) hints.push('SD 卡未挂载，无法读写 LUT 包。');
      if (!d.web_assets) hints.push('SD B:/7CM/WEB/ 缺少 INDEX.HTM / APP.JS / STYLE.CSS；请把 web/ 目录的三个文件复制过去。');
      showConnHint(hints.join(' '));
      return d;
    }).catch(function (e) {
      setInfoText('未连接：' + errText(e));
      showConnHint(errText(e));
      throw e;
    });
  }

  function loadPacks() {
    return api('GET', '/api/v1/packs').then(function (d) {
      state.packs = d.packs || [];
      state.active = d.active || '';
      renderPacks(d.truncated);
    });
  }

  function renderPacks(truncated) {
    var tbody = $('packRows');
    while (tbody.firstChild) tbody.removeChild(tbody.firstChild);
    var activeBadge = $('activeName');
    if (state.active) {
      activeBadge.className = 'badge active';
      activeBadge.textContent = '当前：' + state.active;
    } else {
      activeBadge.className = 'badge active hidden';
    }
    $('emptyList').className = state.packs.length ? 'muted hidden' : 'muted';
    if (truncated) showNotice('包数量较多，列表已截断显示', 'warn');
    state.packs.forEach(function (p) {
      var tr = makeEl('tr', p.valid ? '' : 'invalid');
      tr.appendChild(makeEl('td', '', p.name));
      tr.appendChild(makeEl('td', '', fmtSize(p.size)));
      var ver = p.valid ? ('v' + p.version + (p.version === 1 ? ' 旧版（无动态色度）' : '')) : '-';
      tr.appendChild(makeEl('td', '', ver));
      tr.appendChild(makeEl('td', '', p.valid ? p.count : '-'));
      var st = makeEl('td');
      if (p.valid) {
        st.appendChild(makeEl('span', 'badge ok', '有效'));
      } else {
        st.appendChild(makeEl('span', 'badge bad', '无效：' + (p.error || 'bad_pack')));
      }
      if (p.active) st.appendChild(makeEl('span', 'badge active', '当前使用'));
      if (p.valid && p.version === 1) st.appendChild(makeEl('span', 'badge warn', '旧版'));
      tr.appendChild(st);
      var act = makeEl('td', 'actions');
      var bDet = makeEl('button', '', '详情');
      bDet.type = 'button';
      bDet.addEventListener('click', function () { openDetail(p.name); });
      var bDel = makeEl('button', 'danger', '删除');
      bDel.type = 'button';
      bDel.addEventListener('click', function () { deletePack(p); });
      act.appendChild(bDet);
      act.appendChild(document.createTextNode(' '));
      act.appendChild(bDel);
      tr.appendChild(act);
      tbody.appendChild(tr);
    });
  }

  function renderPackDetail(pack) {
    var box = $('detailBody');
    while (box.firstChild) box.removeChild(box.firstChild);
    $('detailCard').className = 'card';
    $('detailTitle').textContent = '包详情：' + pack.name;
    var meta = makeEl('div', 'detail-meta');
    meta.appendChild(makeEl('span', 'badge ' + (pack.valid ? 'ok' : 'bad'),
      pack.valid ? '校验通过' : ('校验失败：' + (pack.error || 'bad_pack'))));
    meta.appendChild(makeEl('span', 'badge', '大小 ' + fmtSize(pack.size)));
    if (pack.valid) {
      meta.appendChild(makeEl('span', 'badge', '版本 v' + pack.version));
      meta.appendChild(makeEl('span', 'badge', 'Look ' + pack.count));
      if (pack.version === 1) meta.appendChild(makeEl('span', 'badge warn', '旧版（无动态色度）'));
    }
    if (pack.active) meta.appendChild(makeEl('span', 'badge active', '当前使用'));
    box.appendChild(meta);
    if (!pack.valid) return;
    var tbl = makeEl('table', 'looks');
    var thr = makeEl('tr');
    ['#', '短码', '名称', 'ID', '反差/饱和/高光/阴影', '淡化', '强度', '网格', 'coef24', 'v2']
      .forEach(function (h) { thr.appendChild(makeEl('th', '', h)); });
    var thead = makeEl('thead');
    thead.appendChild(thr);
    tbl.appendChild(thead);
    var tbody = makeEl('tbody');
    (pack.looks || []).forEach(function (l, idx) {
      var a = l.adjust || {};
      var tr = makeEl('tr');
      tr.appendChild(makeEl('td', '', idx + 1));
      tr.appendChild(makeEl('td', '', l.code || '-'));
      tr.appendChild(makeEl('td', '', l.name || '-'));
      tr.appendChild(makeEl('td', '', l.id || '-'));
      tr.appendChild(makeEl('td', '',
        [a.contrast, a.saturation, a.highlights, a.shadows].join(' / ')));
      tr.appendChild(makeEl('td', '', a.fade));
      tr.appendChild(makeEl('td', '', (a.strength10 / 10).toFixed(1)));
      tr.appendChild(makeEl('td', '', l.grid ? '是' : '否'));
      tr.appendChild(makeEl('td', '', l.coef24 ? '有' : '无'));
      tr.appendChild(makeEl('td', '', l.v2 ? '是' : '否'));
      tbody.appendChild(tr);
    });
    tbl.appendChild(tbody);
    box.appendChild(tbl);
  }

  function openDetail(name) {
    showNotice('');
    api('GET', '/api/v1/packs/' + encodeURIComponent(name)).then(function (d) {
      renderPackDetail(d.pack);
      $('detailCard').scrollIntoView({ behavior: 'smooth', block: 'start' });
    }).catch(function (e) {
      showNotice(errText(e), 'bad');
    });
  }

  function deletePack(p) {
    var activeWarn = p.active
      ? '\n\n注意：这是当前正在使用的包，删除后会按规则回落到其它包（写 look.conf）。'
      : '';
    if (!window.confirm('确认从 SD 删除包「' + p.name + '」？连同机身同名缓存一并删除。' + activeWarn))
      return;
    showNotice('');
    api('DELETE', '/api/v1/packs/' + encodeURIComponent(p.name)).then(function (d) {
      var msg = '已删除 ' + d.deleted;
      if (d.was_active) {
        msg += d.fallback
          ? ('；活动包已回落到 ' + d.fallback)
          : '；已无剩余包，已写空 look.conf';
        if (!d.fallback_ok) msg += '（回落失败，请在相机端检查）';
      }
      showNotice(msg, d.fallback_ok ? 'ok' : 'warn');
      if ($('detailTitle').textContent === '包详情：' + p.name)
        $('detailCard').className = 'card hidden';
      loadInfo().catch(function () {});
      return loadPacks();
    }).catch(function (e) {
      showNotice(errText(e), 'bad');
    });
  }

  function packStemByteLen(s) {
    try {
      var enc = encodeURIComponent(s);
      var n = 0;
      for (var i = 0; i < enc.length; i++) {
        if (enc.charAt(i) === '%') { n++; i += 2; } else { n++; }
      }
      return n;
    } catch (e) {
      return -1;
    }
  }

  function packStemCharsOk(s) {
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i);
      if (c < 0x80) {
        if (!((c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5A) ||
              (c >= 0x61 && c <= 0x7A) || c === 0x2E || c === 0x5F || c === 0x2D))
          return false;
      } else if (c <= 0x9F) {
        return false;
      } else if (c >= 0xD800 && c <= 0xDBFF) {
        if (i + 1 >= s.length) return false;
        var d = s.charCodeAt(i + 1);
        if (d < 0xDC00 || d > 0xDFFF) return false;
        i++;
      } else if (c >= 0xDC00 && c <= 0xDFFF) {
        return false;
      }
    }
    return true;
  }

  function packNameError(fileName) {
    if (!/\.bin$/i.test(fileName)) return '只接受 .bin 文件';
    var stem = fileName.slice(0, -4);
    var nbytes = packStemByteLen(stem);
    if (!stem || nbytes < 1 || nbytes > 56)
      return '包名长度需为 1..56 字节（UTF-8，中文约 18 字以内）';
    if (!packStemCharsOk(stem) || stem.charAt(0) === '.' ||
        stem.charAt(stem.length - 1) === '.')
      return '包名只能包含字母、数字、点、下划线、连字符或有效 UTF-8 字符，且不以点开头或结尾';
    return null;
  }

  function xhrPut(url, file, onProgress) {
    return new Promise(function (resolve, reject) {
      var xhr = new XMLHttpRequest();
      xhr.open('PUT', url, true);
      if (state.token) xhr.setRequestHeader('X-Cam-Token', state.token);
      xhr.setRequestHeader('Content-Type', 'application/octet-stream');
      xhr.upload.onprogress = function (ev) {
        if (ev.lengthComputable && onProgress)
          onProgress(ev.loaded / ev.total);
      };
      xhr.onload = function () {
        var data = null;
        try { data = xhr.responseText ? JSON.parse(xhr.responseText) : null; } catch (e) { data = null; }
        if (xhr.status === 401)
          reject({ status: 401, code: 'bad_token', message: (data && data.message) || '口令错误' });
        else if (xhr.status >= 200 && xhr.status < 300 && data && data.ok)
          resolve(data);
        else
          reject({ status: xhr.status,
                   code: (data && data.error) || ('http_' + xhr.status),
                   message: (data && data.message) || ('上传失败 (' + xhr.status + ')') });
      };
      xhr.onerror = function () { reject({ code: 'network', message: '网络错误或连接被断开' }); };
      xhr.send(file);
    });
  }

  function uploadFile(file) {
    var err = packNameError(file.name);
    var box = $('uploadBox');
    var msg = $('uploadMsg');
    box.className = 'upload';
    $('uploadName').textContent = file.name + ' (' + fmtSize(file.size) + ')';
    $('uploadBar').style.width = '0%';
    msg.className = 'muted';
    msg.textContent = '准备上传…';
    if (err) {
      msg.className = 'notice bad';
      msg.textContent = err;
      return;
    }
    if (file.size > 65536) {
      msg.className = 'notice bad';
      msg.textContent = '文件超过 64 KB 上限';
      return;
    }
    if (!state.token) {
      msg.className = 'notice bad';
      msg.textContent = '请先填写相机屏上的口令并连接';
      return;
    }
    var stem = file.name.slice(0, -4);
    var url = state.base + '/api/v1/packs/' + encodeURIComponent(stem);
    function onProg(frac) {
      $('uploadBar').style.width = Math.round(frac * 100) + '%';
      msg.textContent = '上传中 ' + Math.round(frac * 100) + '%';
    }
    function done(d) {
      $('uploadBar').style.width = '100%';
      msg.className = 'notice ok';
      msg.textContent = (d.overwritten ? '已覆盖 ' : '上传成功 ') + d.pack.name +
        '（v' + d.pack.version + '，' + d.pack.count + ' looks）';
      renderPackDetail(d.pack);
      loadInfo().catch(function () {});
      loadPacks().catch(function (e) { showNotice(errText(e), 'bad'); });
    }
    xhrPut(url, file, onProg).then(done).catch(function (e) {
      if (e.code === 'exists') {
        if (!window.confirm('SD 上已存在同名包「' + stem + '」，确认覆盖？')) {
          msg.className = 'muted';
          msg.textContent = '已取消覆盖';
          return;
        }
        msg.textContent = '重新上传（覆盖）…';
        return xhrPut(url + '?overwrite=1', file, onProg).then(done);
      }
      throw e;
    }).catch(function (e) {
      msg.className = 'notice bad';
      msg.textContent = errText(e);
      if (e.code === 'bad_token') loadPacks().catch(function () {});
    });
  }

  function bindUpload() {
    var dz = $('dropZone');
    var fi = $('fileInput');
    dz.addEventListener('click', function () { fi.click(); });
    dz.addEventListener('keydown', function (ev) {
      if (ev.key === 'Enter' || ev.key === ' ') { ev.preventDefault(); fi.click(); }
    });
    fi.addEventListener('change', function () {
      if (fi.files && fi.files[0]) uploadFile(fi.files[0]);
      fi.value = '';
    });
    ['dragenter', 'dragover'].forEach(function (evt) {
      dz.addEventListener(evt, function (ev) {
        ev.preventDefault();
        dz.classList.add('over');
      });
    });
    ['dragleave', 'drop'].forEach(function (evt) {
      dz.addEventListener(evt, function (ev) {
        ev.preventDefault();
        dz.classList.remove('over');
      });
    });
    dz.addEventListener('drop', function (ev) {
      var files = ev.dataTransfer && ev.dataTransfer.files;
      if (files && files[0]) uploadFile(files[0]);
    });
  }

  function connect() {
    showNotice('');
    if (isFileMode()) {
      state.base = trimBase($('camBase').value);
      if (!/^https?:\/\/[^/]+/i.test(state.base) && state.base !== '') {
        showNotice('相机地址需形如 http://192.168.1.100:7790', 'bad');
        return;
      }
      try { localStorage.setItem(LS_BASE, state.base); } catch (e) {}
    } else {
      state.base = '';
    }
    state.token = $('token').value.trim();
    try { localStorage.setItem(LS_TOKEN, state.token); } catch (e) {}
    if (!state.token) {
      showNotice('请输入相机屏「网页」页显示的口令', 'warn');
      return;
    }
    loadInfo().then(function () {
      return loadPacks();
    }).then(function () {
      showNotice('');
    }).catch(function (e) {
      showNotice(errText(e), 'bad');
    });
  }

  function init() {
    if (isFileMode()) {
      $('baseWrap').classList.remove('hidden');
      var savedBase = '';
      try { savedBase = localStorage.getItem(LS_BASE) || ''; } catch (e) {}
      $('camBase').value = savedBase;
    }
    var savedToken = '';
    try { savedToken = localStorage.getItem(LS_TOKEN) || ''; } catch (e) {}
    $('token').value = savedToken;
    $('saveBtn').addEventListener('click', connect);
    $('refreshBtn').addEventListener('click', function () {
      if (!state.token) { connect(); return; }
      loadInfo().then(loadPacks).then(function () {
        showNotice('已刷新', 'ok');
      }).catch(function (e) {
        showNotice(errText(e), 'bad');
      });
    });
    $('detailClose').addEventListener('click', function () {
      $('detailCard').className = 'card hidden';
    });
    bindUpload();
    if (savedToken) connect();
  }

  if (document.readyState === 'loading')
    document.addEventListener('DOMContentLoaded', init);
  else
    init();
})();
