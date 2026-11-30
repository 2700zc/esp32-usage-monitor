/* 「连接硬件」设置页 —— 注入到 ZCode 渲染进程。
 *
 * ZCode 的设置侧栏是编译进 app.asar 的 React 组件，官方插件清单只支持
 * skills/commands/hooks/mcpServers，没有 UI 贡献点。这里用 DOM 注入补一个
 * 导航项 + 一个覆盖在设置内容区上的面板，不改 React 树。
 *
 * 按钮要启停桥接、跑脚本，而 file:// 页面起不了进程，所以动作都发给
 * tools/hardware-hub.py（127.0.0.1:8786）。控制服务没起来时降级为只读：
 * 直接问 bridge.py 的 /status，按钮禁用并提示启动命令。
 *
 * 侧栏一旦重渲染导致节点丢失，MutationObserver 会重新插入。
 */
(() => {
  const HUB = 'http://127.0.0.1:8786';
  const BRIDGE = 'http://127.0.0.1:8787';
  const REPO = 'D:\\esp32\\esp32-usage-monitor';
  const SECTION = 'hardware';
  const PANEL_ID = 'zchw-panel';
  const NAV_ATTR = 'data-settings-section-nav';
  const POLL_MS = 2000;
  const HUB_CMD = `python ${REPO}\\tools\\hardware-hub.py`;

  if (window.__zcodeHardwareMenu) return;
  window.__zcodeHardwareMenu = true;

  const ICON = '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" class="lucide lucide-usb size-4 text-foreground" aria-hidden="true"><circle cx="10" cy="7" r="1"/><circle cx="4" cy="20" r="1"/><path d="M4.7 19.3 19 5"/><path d="m21 3-3 1 2 2Z"/><path d="M9.26 7.68 5 12l2 5"/><path d="m10 14 5 2 3.5-3.5"/><path d="m18 12 1-1 1 1-1 1Z"/></svg>';

  const ACTIONS = [
    { id: 'hooks', label: '安装 ZCode 钩子', run: '安装',
      desc: '写入用户级 hooks 配置，幂等且会先备份' },
    { id: 'flash', label: '刷写固件', run: '刷写', confirm: '确认刷写',
      desc: 'python tools/flash.py --yes，会占用串口' },
    { id: 'release', label: '打发布包', run: '打包',
      desc: '产物在 dist/，需要先 pio run' },
  ];

  let panel = null;
  let pollTimer = 0;
  let active = false;

  const el = (tag, style, text) => {
    const node = document.createElement(tag);
    if (style) node.style.cssText = style;
    if (text != null) node.textContent = text;
    return node;
  };

  const card = (children) => {
    const box = el('div', 'border:1px solid var(--color-border);border-radius:12px;background:var(--color-surface);padding:18px 20px;margin-bottom:16px;');
    for (const child of children) box.appendChild(child);
    return box;
  };

  const row = (title, desc, control) => {
    const wrap = el('div', 'display:flex;align-items:center;justify-content:space-between;gap:20px;padding:10px 0;');
    const text = el('div', 'min-width:0;');
    text.appendChild(el('div', 'font-size:14px;font-weight:500;color:var(--color-foreground);', title));
    if (desc) text.appendChild(el('div', 'font-size:12px;line-height:1.6;color:var(--color-foreground-subtle);margin-top:3px;', desc));
    wrap.appendChild(text);
    if (control) wrap.appendChild(control);
    return wrap;
  };

  const button = (label, onClick) => {
    const b = el('button', 'flex:none;border:1px solid var(--color-border);border-radius:8px;background:transparent;color:var(--color-foreground);font-size:12px;padding:6px 12px;cursor:pointer;transition:background .15s,color .15s,border-color .15s;', label);
    b.type = 'button';
    b.addEventListener('mouseenter', () => { if (!b.disabled) b.style.background = 'var(--color-surface-hover)'; });
    b.addEventListener('mouseleave', () => { b.style.background = 'transparent'; });
    b.addEventListener('click', onClick);
    return b;
  };

  const badge = (text, color) => {
    const wrap = el('span', 'display:inline-flex;align-items:center;gap:6px;font-size:12px;color:var(--color-foreground-subtle);flex:none;');
    wrap.appendChild(el('span', `width:7px;height:7px;border-radius:50%;background:${color};box-shadow:0 0 0 3px ${color}22;`));
    wrap.appendChild(el('span', null, text));
    return wrap;
  };

  const copy = (b, text) => {
    const old = b.textContent;
    const done = () => { b.textContent = '已复制'; setTimeout(() => { b.textContent = old; }, 1200); };
    const fallback = () => {
      const ta = el('textarea', 'position:fixed;left:-9999px;top:0;');
      ta.value = text;
      document.body.appendChild(ta);
      ta.select();
      try { document.execCommand('copy'); done(); } catch (_) {}
      ta.remove();
    };
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(done, fallback);
    } else {
      fallback();
    }
  };

  const buildPanel = () => {
    const root = el('div', 'position:absolute;inset:0;z-index:30;overflow-y:auto;background:var(--color-background);box-sizing:border-box;padding:36px 44px;');
    root.id = PANEL_ID;
    root.setAttribute('data-zcode-hardware-panel', 'true');
    const inner = el('div', 'max-width:860px;margin:0 auto;');
    root.appendChild(inner);

    inner.appendChild(el('h1', 'margin:0;font-size:30px;line-height:1.2;font-weight:600;letter-spacing:-0.02em;color:var(--color-foreground);', '连接硬件'));
    inner.appendChild(el('p', 'margin:8px 0 24px;font-size:13px;line-height:1.7;color:var(--color-foreground-subtle);',
      'ESP32 用量显示器通过本机桥接读取 ZCode 状态。启停桥接、装钩子、刷写和打包都在这一页完成。'));

    const notice = el('div', 'display:none;align-items:center;justify-content:space-between;gap:16px;border:1px solid #f59e0b55;border-radius:12px;background:rgba(245,158,11,.08);padding:12px 16px;margin-bottom:16px;');
    notice.appendChild(el('div', 'font-size:12px;line-height:1.6;color:var(--color-foreground-subtle);',
      '控制服务没有运行，按钮暂时不可用。先启动它，桥接也会跟着起来。'));
    notice.appendChild(button('复制启动命令', (e) => copy(e.currentTarget, HUB_CMD)));

    const bridgeBadge = el('span');
    const deviceBadge = el('span');
    const deviceDesc = el('div', 'font-size:12px;line-height:1.6;color:var(--color-foreground-subtle);margin-top:3px;', '尚未收到设备轮询');
    const bridgeHint = el('div', 'font-size:12px;line-height:1.6;color:var(--color-foreground-subtle);margin-top:8px;');
    const msg = el('div', 'font-size:12px;line-height:1.6;color:#ef4444;margin-top:8px;min-height:0;');

    let hubUp = false;
    const post = async (path, body) => {
      const res = await fetch(HUB + path, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-ZCode-HW': '1' },
        body: JSON.stringify(body || {}),
      });
      let payload = {};
      try { payload = await res.json(); } catch (_) {}
      if (!res.ok || payload.ok === false) throw new Error(payload.error || ('HTTP ' + res.status));
      return payload;
    };

    const act = async (btn, path, body) => {
      if (!hubUp) return;
      btn.disabled = true;
      msg.textContent = '';
      try {
        await post(path, body);
      } catch (err) {
        msg.textContent = '操作失败：' + (err && err.message ? err.message : String(err));
      } finally {
        btn.disabled = false;
        pollNow();
      }
    };

    const startBtn = button('启动', (e) => act(e.currentTarget, '/bridge/start'));
    const stopBtn = button('停止', (e) => act(e.currentTarget, '/bridge/stop'));
    const restartBtn = button('重启', (e) => act(e.currentTarget, '/bridge/restart'));
    const refreshBtn = button('刷新', () => pollNow());

    const statusRow = el('div', 'display:flex;align-items:center;justify-content:space-between;gap:20px;');
    const statusText = el('div', 'min-width:0;');
    statusText.appendChild(el('div', 'font-size:14px;font-weight:500;color:var(--color-foreground);', '桥接服务'));
    statusText.appendChild(el('div', 'font-size:12px;line-height:1.6;color:var(--color-foreground-subtle);margin-top:3px;',
      'tools/agent-bridge/bridge.py · HTTP 127.0.0.1:8787 · UDP 8788'));
    statusRow.appendChild(statusText);
    const statusRight = el('div', 'display:flex;align-items:center;gap:10px;flex:none;');
    statusRight.appendChild(bridgeBadge);
    statusRight.appendChild(startBtn);
    statusRight.appendChild(stopBtn);
    statusRight.appendChild(restartBtn);
    statusRight.appendChild(refreshBtn);
    statusRow.appendChild(statusRight);

    const deviceRow = el('div', 'display:flex;align-items:center;justify-content:space-between;gap:20px;border-top:1px solid var(--color-border);margin-top:14px;padding-top:14px;');
    const deviceLeft = el('div', 'min-width:0;');
    deviceLeft.appendChild(el('div', 'font-size:14px;font-weight:500;color:var(--color-foreground);', '设备'));
    deviceLeft.appendChild(deviceDesc);
    deviceLeft.appendChild(bridgeHint);
    deviceRow.appendChild(deviceLeft);
    deviceRow.appendChild(deviceBadge);

    inner.appendChild(notice);
    inner.appendChild(card([statusRow, deviceRow, msg]));

    const actionButtons = [];
    const actionRows = ACTIONS.map((spec, index) => {
      const ctl = el('div', 'display:flex;align-items:center;gap:8px;flex:none;');
      const runBtn = button(spec.run, (e) => runAction(spec, e.currentTarget));
      if (spec.confirm) {
        runBtn.dataset.label = spec.run;
        runBtn.dataset.confirm = spec.confirm;
      }
      actionButtons.push(runBtn);
      ctl.appendChild(runBtn);
      const r = row(spec.label, spec.desc, ctl);
      if (index > 0) r.style.borderTop = '1px solid var(--color-border)';
      return r;
    });
    inner.appendChild(card([el('div', 'font-size:14px;font-weight:500;color:var(--color-foreground);margin-bottom:6px;', '维护动作'), ...actionRows]));

    function runAction(spec, btn) {
      if (spec.confirm && btn.dataset.armed !== '1') {
        btn.dataset.armed = '1';
        btn.textContent = spec.confirm;
        btn.style.borderColor = '#ef4444';
        btn.style.color = '#ef4444';
        setTimeout(() => {
          if (btn.dataset.armed === '1') disarm(btn);
        }, 4000);
        return;
      }
      disarm(btn);
      act(btn, '/job', { action: spec.id });
    }

    function disarm(btn) {
      delete btn.dataset.armed;
      btn.textContent = btn.dataset.label || '运行';
      btn.style.borderColor = '';
      btn.style.color = '';
    }

    const jobTitle = el('div', 'font-size:14px;font-weight:500;color:var(--color-foreground);');
    const jobPre = el('pre', 'margin:10px 0 0;padding:10px 12px;border-radius:8px;background:var(--color-background);border:1px solid var(--color-border);font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:11px;line-height:1.6;color:var(--color-foreground-subtle);white-space:pre-wrap;word-break:break-all;max-height:220px;overflow:auto;');
    const jobCard = card([jobTitle, jobPre]);
    jobCard.style.display = 'none';
    inner.appendChild(jobCard);

    const note = el('div', 'font-size:12px;line-height:1.7;color:var(--color-foreground-subtle);');
    note.innerHTML = '仓库：<code style="font-family:ui-monospace,Menlo,monospace;">' + REPO +
      '</code><br>桥接由控制服务托管；控制服务随开机启动，也可以运行上面的命令手动拉起。';
    inner.appendChild(note);

    const setActionsEnabled = (on) => {
      for (const b of actionButtons) b.disabled = !on;
      startBtn.disabled = !on;
      stopBtn.disabled = !on;
    };

    const render = (st) => {
      hubUp = true;
      notice.style.display = 'none';
      const b = st.bridge || {};
      const d = b.detail || null;
      const running = !!b.running;
      const managed = !!b.managed;
      const up = d && d.bridge && typeof d.bridge.uptime === 'number' ? d.bridge.uptime : 0;
      const h = Math.floor(up / 3600);
      const m = Math.floor((up % 3600) / 60);
      bridgeBadge.replaceChildren(badge(running ? '在线' + (up ? ` · ${h ? h + 'h ' : ''}${m}m` : '') : '未运行',
        running ? '#22c55e' : '#ef4444'));
      startBtn.style.display = running ? 'none' : '';
      stopBtn.style.display = running && managed ? '' : 'none';
      restartBtn.style.display = running ? '' : 'none';
      restartBtn.disabled = running && !managed;
      bridgeHint.textContent = running && !managed
        ? '桥接是外部进程启动的，这里只能看状态；重启控制服务后由面板接管。' : '';

      const dev = (d && d.device) || {};
      const seen = typeof dev.last_seen === 'number' ? dev.last_seen : null;
      deviceBadge.replaceChildren(badge(dev.online ? '在线' : '离线', dev.online ? '#22c55e' : '#ef4444'));
      deviceDesc.textContent = dev.online
        ? `${dev.ip || '未知地址'} · 最近心跳 ${seen == null ? '?' : seen.toFixed(1) + 's'} 前`
        : (dev.ip ? `最后地址 ${dev.ip} · ${seen == null ? '?' : Math.round(seen) + 's'} 前` : '尚未收到设备轮询');

      const job = st.job;
      if (!job) {
        jobCard.style.display = 'none';
        setActionsEnabled(true);
      } else {
        jobCard.style.display = '';
        const tail = job.status === 'running' ? ' · 运行中' : job.status === 'done' ? ' · 完成' : ' · 失败';
        jobTitle.textContent = job.label + tail;
        jobTitle.style.color = job.status === 'failed' ? '#ef4444' : 'var(--color-foreground)';
        jobPre.textContent = (job.lines || []).slice(-12).join('\n') || '（还没有输出）';
        jobPre.scrollTop = jobPre.scrollHeight;
        setActionsEnabled(job.status !== 'running');
      }
    };

    const renderDirect = (d) => {
      hubUp = false;
      notice.style.display = 'flex';
      setActionsEnabled(false);
      const running = !!d;
      const up = running && d.bridge && typeof d.bridge.uptime === 'number' ? d.bridge.uptime : 0;
      bridgeBadge.replaceChildren(badge(running ? '在线（只读）' : '未运行', running ? '#f59e0b' : '#ef4444'));
      startBtn.style.display = 'none';
      stopBtn.style.display = 'none';
      restartBtn.style.display = 'none';
      bridgeHint.textContent = running ? '能读到桥接状态，但控制服务没起来，不能启停或跑脚本。' : '';
      const dev = (d && d.device) || {};
      const seen = typeof dev.last_seen === 'number' ? dev.last_seen : null;
      deviceBadge.replaceChildren(badge(dev.online ? '在线' : '离线', dev.online ? '#22c55e' : '#ef4444'));
      deviceDesc.textContent = dev.online
        ? `${dev.ip || '未知地址'} · 最近心跳 ${seen == null ? '?' : seen.toFixed(1) + 's'} 前`
        : (dev.ip ? `最后地址 ${dev.ip}` : '尚未收到设备轮询');
    };

    const pollBridge = async () => {
      try {
        const res = await fetch(BRIDGE + '/status', { cache: 'no-store' });
        renderDirect(res.ok ? await res.json() : null);
      } catch (_) {
        renderDirect(null);
      }
    };

    let timer = 0;
    const poll = async () => {
      try {
        const res = await fetch(HUB + '/state', { cache: 'no-store' });
        if (!res.ok) throw new Error('HTTP ' + res.status);
        render(await res.json());
      } catch (_) {
        await pollBridge();
      }
      if (active) timer = setTimeout(poll, POLL_MS);
      pollTimer = timer;
    };

    const pollNow = () => {
      clearTimeout(timer);
      poll();
    };

    pollNow();
    return root;
  };

  const stopPolling = () => {
    if (pollTimer) {
      clearTimeout(pollTimer);
      pollTimer = 0;
    }
  };

  const hide = () => {
    active = false;
    stopPolling();
    if (panel && panel.parentNode) panel.parentNode.removeChild(panel);
    panel = null;
    const frame = document.querySelector('[data-settings-content-frame]');
    if (frame && frame.dataset.zchwPos === '1') {
      frame.style.position = '';
      delete frame.dataset.zchwPos;
    }
    const item = navItem();
    if (item) item.classList.remove('bg-surface-hover', 'text-foreground');
  };

  const show = () => {
    const frame = document.querySelector('[data-settings-content-frame]');
    if (!frame) return;
    active = true;
    if (getComputedStyle(frame).position === 'static') {
      frame.style.position = 'relative';
      frame.dataset.zchwPos = '1';
    }
    if (!panel || panel.parentNode !== frame) {
      if (panel && panel.parentNode) panel.parentNode.removeChild(panel);
      panel = buildPanel();
      frame.appendChild(panel);
    }
    for (const other of document.querySelectorAll(`[${NAV_ATTR}]`)) {
      if (other.getAttribute(NAV_ATTR) !== SECTION) other.classList.remove('bg-surface-hover');
    }
    const item = navItem();
    if (item) item.classList.add('bg-surface-hover', 'text-foreground');
  };

  const navItem = () => document.querySelector(`[${NAV_ATTR}="${SECTION}"]`);

  const makeItem = () => {
    const template = document.querySelector(`[${NAV_ATTR}="shortcuts"]`) || document.querySelector(`[${NAV_ATTR}]`);
    if (!template) return null;
    const btn = template.cloneNode(true);
    btn.setAttribute('data-testid', 'settings-section-nav-' + SECTION);
    btn.setAttribute(NAV_ATTR, SECTION);
    btn.setAttribute('aria-label', '连接硬件');
    btn.removeAttribute('aria-current');
    btn.classList.remove('bg-surface-hover', 'text-foreground');
    const span = btn.querySelector('span.flex.size-4');
    if (span) span.innerHTML = ICON;
    const label = btn.querySelector('.truncate');
    if (label) label.textContent = '连接硬件';
    btn.addEventListener('click', (e) => {
      e.preventDefault();
      e.stopPropagation();
      show();
    });
    return btn;
  };

  const ensureItem = () => {
    if (navItem()) return;
    const group = document.querySelector('[aria-labelledby="settings-sidebar-group-basics"]');
    if (!group) return;
    const item = makeItem();
    if (!item) return;
    group.appendChild(item);
    if (active) show();
  };

  const onDocumentClick = (e) => {
    if (!active) return;
    const target = e.target instanceof Element ? e.target : null;
    if (!target) return;
    if (target.closest('#' + PANEL_ID) || target.closest(`[${NAV_ATTR}="${SECTION}"]`)) return;
    const other = target.closest(`[${NAV_ATTR}]`);
    if (other) hide();
  };

  const onKey = (e) => {
    if (e.key === 'Escape' && active) hide();
  };

  document.addEventListener('click', onDocumentClick, true);
  document.addEventListener('keydown', onKey, true);

  const observer = new MutationObserver(() => {
    if (!document.querySelector('[data-settings-content-frame]')) {
      if (active) hide();
      return;
    }
    ensureItem();
    if (active && panel && !panel.isConnected) show();
  });
  observer.observe(document.documentElement, { childList: true, subtree: true });

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', ensureItem, { once: true });
  } else {
    ensureItem();
  }
})();
