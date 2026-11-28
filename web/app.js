(function () {
  'use strict';

  const state = {
    mode: 'single',
    segments: 8,
    filter: 'all',
    activeCategory: 'video_audio',
    selectedPreset: 'best',
    probeData: null,
    jobs: [],
    system: null,
    sseConnected: false
  };

  const els = {
    brandLogo: document.getElementById('brand-logo'),
    themeToggle: document.getElementById('theme-toggle'),
    themeLabel: document.getElementById('theme-label'),
    themeSun: document.getElementById('theme-icon-sun'),
    themeMoon: document.getElementById('theme-icon-moon'),
    connStatus: document.getElementById('connection-status'),
    connLabel: document.getElementById('connection-label'),
    navQueueCount: document.getElementById('nav-queue-count'),

    captureForm: document.getElementById('capture-form'),
    modeSingle: document.getElementById('mode-single'),
    modeBatch: document.getElementById('mode-batch'),
    singleGroup: document.getElementById('single-input-group'),
    batchGroup: document.getElementById('batch-input-group'),
    urlInput: document.getElementById('url-input'),
    batchInput: document.getElementById('batch-input'),
    pasteBtn: document.getElementById('paste-btn'),
    clearBtn: document.getElementById('clear-btn'),
    batchClearBtn: document.getElementById('batch-clear-btn'),
    platformIndicator: document.getElementById('platform-indicator'),
    platformName: document.getElementById('platform-name'),
    urlError: document.getElementById('url-error'),
    primaryActionBtn: document.getElementById('primary-action-btn'),
    quickDownloadBtn: document.getElementById('quick-download-btn'),
    quickPresetSelect: document.getElementById('quick-preset-select'),

    inspectorDismiss: document.getElementById('inspector-dismiss'),
    inspectorEmpty: document.getElementById('inspector-empty'),
    inspectorLoading: document.getElementById('inspector-loading'),
    inspectorError: document.getElementById('inspector-error'),
    inspectorErrorMsg: document.getElementById('inspector-error-msg'),
    inspectorRetryBtn: document.getElementById('inspector-retry-btn'),
    inspectorLoaded: document.getElementById('inspector-loaded'),
    probeThumb: document.getElementById('probe-thumb'),
    probeThumbFallback: document.getElementById('probe-thumb-fallback'),
    probePlatform: document.getElementById('probe-platform'),
    probeTitle: document.getElementById('probe-title'),
    probeDetails: document.getElementById('probe-details'),
    formatGrid: document.getElementById('panel-formats'),
    startDownloadBtn: document.getElementById('start-download-btn'),

    queueSummary: document.getElementById('queue-summary'),
    clearCompletedBtn: document.getElementById('clear-completed-btn'),
    queueEmpty: document.getElementById('queue-empty'),
    queueEmptyTitle: document.getElementById('queue-empty-title'),
    queueEmptyDesc: document.getElementById('queue-empty-desc'),
    queueError: document.getElementById('queue-error'),
    queueErrorMsg: document.getElementById('queue-error-msg'),
    queueReconnectBtn: document.getElementById('queue-reconnect-btn'),
    queueList: document.getElementById('queue-list'),

    telCores: document.getElementById('tel-cores'),
    telWorkers: document.getElementById('tel-workers'),
    telActive: document.getElementById('tel-active'),
    telDisk: document.getElementById('tel-disk'),
    telTtl: document.getElementById('tel-ttl'),
    telUptime: document.getElementById('tel-uptime'),
    liveAnnouncer: document.getElementById('live-announcer')
  };

  function announce(msg) {
    if (!els.liveAnnouncer) return;
    els.liveAnnouncer.textContent = '';
    requestAnimationFrame(function () {
      els.liveAnnouncer.textContent = msg;
    });
  }

  function applyTheme(theme) {
    const isDark = theme === 'dark';
    document.documentElement.setAttribute('data-theme', isDark ? 'dark' : 'light');
    els.brandLogo.src = isDark ? 'assets/logo-dark.png' : 'assets/logo-light.png';
    els.themeToggle.setAttribute('aria-pressed', String(isDark));
    els.themeToggle.setAttribute('aria-label', isDark ? 'Switch to light theme' : 'Switch to dark theme');
    els.themeLabel.textContent = isDark ? 'Light' : 'Dark';
    try {
      localStorage.setItem('tornado_theme', isDark ? 'dark' : 'light');
    } catch (e) {}
  }

  function initTheme() {
    const current = document.documentElement.getAttribute('data-theme') || 'light';
    applyTheme(current);
    els.themeToggle.addEventListener('click', function () {
      const next = document.documentElement.getAttribute('data-theme') === 'dark' ? 'light' : 'dark';
      applyTheme(next);
    });
  }

  function detectPlatform(urlStr) {
    try {
      const u = new URL(urlStr.trim());
      const host = u.hostname.toLowerCase();
      if (host === 'youtu.be' || host.endsWith('.youtu.be') || host === 'youtube.com' || host.endsWith('.youtube.com')) {
        return 'YouTube';
      }
      if (host === 'instagram.com' || host.endsWith('.instagram.com') || host === 'instagr.am') {
        return 'Instagram';
      }
      if (host === 'tiktok.com' || host.endsWith('.tiktok.com')) {
        return 'TikTok';
      }
      if (host === 'threads.net' || host.endsWith('.threads.net') || host === 'threads.com' || host.endsWith('.threads.com')) {
        return 'Threads';
      }
    } catch (e) {}
    return null;
  }

  function updatePlatformIndicator() {
    if (state.mode !== 'single') {
      els.platformIndicator.hidden = true;
      return;
    }
    const detected = detectPlatform(els.urlInput.value);
    if (detected) {
      els.platformName.textContent = detected;
      els.platformIndicator.hidden = false;
    } else {
      els.platformIndicator.hidden = true;
    }
  }

  function showUrlError(msg) {
    if (!msg) {
      els.urlError.hidden = true;
      els.urlError.textContent = '';
      els.urlInput.removeAttribute('aria-invalid');
      els.batchInput.removeAttribute('aria-invalid');
      return;
    }
    els.urlError.textContent = msg;
    els.urlError.hidden = false;
    if (state.mode === 'single') {
      els.urlInput.setAttribute('aria-invalid', 'true');
      els.urlInput.focus();
    } else {
      els.batchInput.setAttribute('aria-invalid', 'true');
      els.batchInput.focus();
    }
  }

  function setMode(mode) {
    state.mode = mode;
    const isSingle = mode === 'single';
    els.modeSingle.classList.toggle('is-active', isSingle);
    els.modeBatch.classList.toggle('is-active', !isSingle);
    els.modeSingle.setAttribute('aria-pressed', String(isSingle));
    els.modeBatch.setAttribute('aria-pressed', String(!isSingle));
    els.singleGroup.hidden = !isSingle;
    els.batchGroup.hidden = isSingle;
    els.primaryActionBtn.textContent = isSingle ? 'Analyze URL' : 'Queue Batch';
    els.quickDownloadBtn.hidden = !isSingle;
    showUrlError('');
    updatePlatformIndicator();
  }

  function setInspectorState(view, errText) {
    els.inspectorEmpty.hidden = view !== 'empty';
    els.inspectorLoading.hidden = view !== 'loading';
    els.inspectorError.hidden = view !== 'error';
    els.inspectorLoaded.hidden = view !== 'loaded';
    els.inspectorDismiss.hidden = view === 'empty';
    if (view === 'error') {
      els.inspectorErrorMsg.textContent = errText || 'Could not inspect this URL.';
    }
  }

  function formatDuration(sec) {
    if (!sec || sec <= 0) return 'Unknown length';
    const h = Math.floor(sec / 3600);
    const m = Math.floor((sec % 3600) / 60);
    const s = Math.floor(sec % 60);
    if (h > 0) {
      return h + ':' + String(m).padStart(2, '0') + ':' + String(s).padStart(2, '0');
    }
    return m + ':' + String(s).padStart(2, '0');
  }

  function formatBytes(bytes) {
    if (!bytes || bytes <= 0) return '0 B';
    const units = ['B', 'KB', 'MB', 'GB', 'TB'];
    let i = 0;
    let val = bytes;
    while (val >= 1024 && i < units.length - 1) {
      val /= 1024;
      i++;
    }
    return (i === 0 ? Math.round(val) : val.toFixed(1)) + ' ' + units[i];
  }

  function formatSpeed(bps) {
    if (!bps || bps <= 0) return '--';
    return formatBytes(bps) + '/s';
  }

  function formatEta(sec) {
    if (sec === null || sec === undefined || sec < 0) return '--';
    if (sec === 0) return '0s';
    const m = Math.floor(sec / 60);
    const s = sec % 60;
    return m > 0 ? m + 'm ' + s + 's' : s + 's';
  }

  function renderFormats() {
    if (!state.probeData) return;
    const all = state.probeData.formats || [];
    const filtered = all.filter(function (f) {
      return f.category === state.activeCategory;
    });

    els.formatGrid.textContent = '';
    if (filtered.length === 0) {
      const emptyNote = document.createElement('p');
      emptyNote.className = 'field-hint';
      emptyNote.textContent = 'No presets in this category.';
      els.formatGrid.appendChild(emptyNote);
      return;
    }

    const hasCurrent = filtered.some(function (f) { return f.id === state.selectedPreset; });
    if (!hasCurrent) {
      state.selectedPreset = filtered[0].id;
    }

    filtered.forEach(function (fmt) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'format-option' + (fmt.id === state.selectedPreset ? ' is-selected' : '');
      btn.setAttribute('aria-pressed', String(fmt.id === state.selectedPreset));

      const titleSpan = document.createElement('span');
      titleSpan.className = 'format-option-title';
      titleSpan.textContent = fmt.label;

      const subSpan = document.createElement('span');
      subSpan.className = 'format-option-sub';
      subSpan.textContent = fmt.resolution + ' / ' + String(fmt.ext || '').toUpperCase();

      btn.appendChild(titleSpan);
      btn.appendChild(subSpan);
      btn.addEventListener('click', function () {
        state.selectedPreset = fmt.id;
        renderFormats();
      });
      els.formatGrid.appendChild(btn);
    });
  }

  function renderProbeResult(data) {
    state.probeData = data;
    els.probePlatform.textContent = data.platform || 'media';
    els.probeTitle.textContent = data.title || 'Untitled media';
    const parts = [];
    if (data.uploader) parts.push(data.uploader);
    parts.push(formatDuration(data.duration_sec));
    els.probeDetails.textContent = parts.join(' | ');

    els.probeThumb.onerror = function () {
      els.probeThumb.hidden = true;
      els.probeThumbFallback.hidden = false;
    };

    if (data.thumbnail) {
      els.probeThumb.src = data.thumbnail;
      els.probeThumb.hidden = false;
      els.probeThumbFallback.hidden = true;
    } else {
      els.probeThumb.removeAttribute('src');
      els.probeThumb.hidden = true;
      els.probeThumbFallback.hidden = false;
    }

    const tabs = document.querySelectorAll('.format-tabs [role="tab"]');
    state.activeCategory = 'video_audio';
    tabs.forEach(function (t) {
      const selected = t.getAttribute('data-category') === state.activeCategory;
      t.setAttribute('aria-selected', String(selected));
      t.setAttribute('tabindex', selected ? '0' : '-1');
    });
    renderFormats();
    setInspectorState('loaded');
    announce('Media inspection complete: ' + (data.title || 'ready'));
  }

  async function probeSingleUrl(url) {
    showUrlError('');
    setInspectorState('loading');
    els.primaryActionBtn.disabled = true;

    try {
      const res = await fetch('/api/probe', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ url: url })
      });
      const data = await res.json();
      if (!res.ok) {
        setInspectorState('error', data.error || 'Inspection failed.');
        return;
      }
      renderProbeResult(data);
    } catch (err) {
      setInspectorState('error', 'Cannot reach Tornado API. Verify the server is running.');
    } finally {
      els.primaryActionBtn.disabled = false;
    }
  }

  async function enqueueDownload(urls, presetId) {
    const payload = urls.length === 1
      ? { url: urls[0], preset_id: presetId, segments: state.segments }
      : { urls: urls, preset_id: presetId, segments: state.segments };

    const res = await fetch('/api/download', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(payload)
    });
    const data = await res.json();
    if (!res.ok) {
      throw new Error(data.error || 'Failed to enqueue download.');
    }
    await refreshJobs();
    announce('Download queued.');
    return data;
  }

  function isActiveStatus(status) {
    return status === 'queued' || status === 'probing' || status === 'downloading' || status === 'muxing';
  }

  function renderQueue() {
    const filtered = state.jobs.filter(function (j) {
      if (state.filter === 'active') return isActiveStatus(j.status);
      if (state.filter === 'completed') return j.status === 'completed';
      return true;
    });

    const activeCount = state.jobs.filter(function (j) { return isActiveStatus(j.status); }).length;
    els.navQueueCount.textContent = String(activeCount > 0 ? activeCount : state.jobs.length);
    els.queueSummary.textContent = state.jobs.length + (state.jobs.length === 1 ? ' item' : ' items');

    if (!state.sseConnected && state.jobs.length === 0 && els.queueError.hidden === false) {
      els.queueEmpty.hidden = true;
      els.queueList.hidden = true;
      return;
    }

    if (filtered.length === 0) {
      els.queueEmpty.hidden = false;
      els.queueList.hidden = true;
      els.queueList.textContent = '';
      if (state.jobs.length > 0 && state.filter === 'active') {
        els.queueEmptyTitle.textContent = 'No active transfers';
        els.queueEmptyDesc.textContent = 'All queued items have finished or stopped. Switch to All to view them.';
      } else if (state.jobs.length > 0 && state.filter === 'completed') {
        els.queueEmptyTitle.textContent = 'No completed transfers yet';
        els.queueEmptyDesc.textContent = 'Active or failed items are listed under All.';
      } else {
        els.queueEmptyTitle.textContent = 'Transfer queue is empty';
        els.queueEmptyDesc.textContent = 'Analyze a link or submit a batch above to begin a multicore download.';
      }
      return;
    }

    els.queueEmpty.hidden = true;
    els.queueList.hidden = false;
    els.queueList.textContent = '';

    filtered.forEach(function (job) {
      const li = document.createElement('li');
      li.className = 'job-row';

      const top = document.createElement('div');
      top.className = 'job-top';

      const identity = document.createElement('div');
      identity.className = 'job-identity';

      const plat = document.createElement('span');
      plat.className = 'job-platform';
      plat.textContent = job.platform || 'media';

      const title = document.createElement('span');
      title.className = 'job-title';
      title.textContent = job.title || job.url;

      identity.appendChild(plat);
      identity.appendChild(title);

      const statusEl = document.createElement('span');
      const statusClass = isActiveStatus(job.status)
        ? ' is-active'
        : (job.status === 'completed' ? ' is-completed' : (job.status === 'failed' ? ' is-failed' : ''));
      statusEl.className = 'job-status' + statusClass;
      statusEl.textContent = job.status + ' (' + Math.round(job.progress_pct || 0) + '%)';

      top.appendChild(identity);
      top.appendChild(statusEl);
      li.appendChild(top);

      const track = document.createElement('div');
      track.className = 'progress-track';
      track.setAttribute('role', 'progressbar');
      track.setAttribute('aria-valuemin', '0');
      track.setAttribute('aria-valuemax', '100');
      track.setAttribute('aria-valuenow', String(Math.round(job.progress_pct || 0)));

      const fill = document.createElement('div');
      fill.className = 'progress-fill' + (job.status === 'completed' ? ' is-completed' : (job.status === 'failed' ? ' is-failed' : ''));
      fill.style.width = Math.max(0, Math.min(100, job.progress_pct || 0)) + '%';
      track.appendChild(fill);
      li.appendChild(track);

      if (job.error) {
        const errP = document.createElement('p');
        errP.className = 'job-error-text';
        errP.textContent = job.error;
        li.appendChild(errP);
      }

      const bottom = document.createElement('div');
      bottom.className = 'job-bottom';

      const metrics = document.createElement('div');
      metrics.className = 'job-metrics';

      const presetSpan = document.createElement('span');
      presetSpan.textContent = job.preset_label || job.preset_id;
      metrics.appendChild(presetSpan);

      const sizeSpan = document.createElement('span');
      sizeSpan.textContent = job.total_bytes > 0
        ? formatBytes(job.downloaded_bytes) + ' / ' + formatBytes(job.total_bytes)
        : formatBytes(job.downloaded_bytes);
      metrics.appendChild(sizeSpan);

      if (isActiveStatus(job.status)) {
        const speedSpan = document.createElement('span');
        speedSpan.textContent = formatSpeed(job.speed_bps);
        metrics.appendChild(speedSpan);

        const etaSpan = document.createElement('span');
        etaSpan.textContent = 'ETA ' + formatEta(job.eta_sec);
        metrics.appendChild(etaSpan);
      }

      const actions = document.createElement('div');
      actions.className = 'job-actions';

      if (job.status === 'completed') {
        const saveLink = document.createElement('a');
        saveLink.className = 'btn btn-accent btn-sm';
        saveLink.href = '/api/files/' + encodeURIComponent(job.id);
        saveLink.setAttribute('download', job.filename || 'download');
        saveLink.textContent = 'Save File';
        actions.appendChild(saveLink);
      }

      if (job.status === 'failed' || job.status === 'cancelled') {
        const retryBtn = document.createElement('button');
        retryBtn.type = 'button';
        retryBtn.className = 'btn btn-secondary btn-sm';
        retryBtn.textContent = 'Retry';
        retryBtn.addEventListener('click', async function () {
          await fetch('/api/jobs/' + encodeURIComponent(job.id) + '/retry', { method: 'POST' });
          await refreshJobs();
        });
        actions.appendChild(retryBtn);
      }

      const removeBtn = document.createElement('button');
      removeBtn.type = 'button';
      removeBtn.className = 'btn btn-ghost btn-sm';
      removeBtn.textContent = isActiveStatus(job.status) ? 'Cancel' : 'Remove';
      removeBtn.addEventListener('click', async function () {
        await fetch('/api/jobs/' + encodeURIComponent(job.id), { method: 'DELETE' });
        await refreshJobs();
      });
      actions.appendChild(removeBtn);

      bottom.appendChild(metrics);
      bottom.appendChild(actions);
      li.appendChild(bottom);
      els.queueList.appendChild(li);
    });
  }

  function renderSystem(sys) {
    if (!sys) return;
    state.system = sys;
    els.telCores.textContent = String(sys.cpu_cores);
    els.telWorkers.textContent = String(sys.worker_threads) + ' (' + sys.active_workers + ' busy)';
    els.telActive.textContent = String(sys.active_workers + sys.queued_tasks);
    els.telDisk.textContent = sys.disk_free_bytes ? formatBytes(sys.disk_free_bytes) : '--';
    els.telTtl.textContent = sys.ttl_minutes ? (sys.ttl_minutes + 'm') : '--';
    const up = sys.uptime_sec || 0;
    const h = Math.floor(up / 3600);
    const m = Math.floor((up % 3600) / 60);
    els.telUptime.textContent = h > 0 ? (h + 'h ' + m + 'm') : (m + 'm');
    els.connLabel.textContent = sys.cpu_cores + ' cores online';
    els.connStatus.classList.add('is-online');
    els.connStatus.classList.remove('is-offline');
  }

  function setOfflineState() {
    state.sseConnected = false;
    els.connLabel.textContent = 'Offline';
    els.connStatus.classList.remove('is-online');
    els.connStatus.classList.add('is-offline');
    if (state.jobs.length === 0) {
      els.queueError.hidden = false;
      els.queueEmpty.hidden = true;
    }
  }

  async function refreshJobs() {
    try {
      const [jobsRes, sysRes] = await Promise.all([
        fetch('/api/jobs'),
        fetch('/api/system')
      ]);
      if (jobsRes.ok) {
        const jd = await jobsRes.json();
        state.jobs = jd.jobs || [];
        els.queueError.hidden = true;
        renderQueue();
      }
      if (sysRes.ok) {
        const sd = await sysRes.json();
        renderSystem(sd);
      }
    } catch (e) {
      setOfflineState();
    }
  }

  let eventSource = null;
  function connectEvents() {
    if (eventSource) {
      eventSource.close();
    }
    eventSource = new EventSource('/api/events');
    eventSource.addEventListener('open', function () {
      state.sseConnected = true;
      els.queueError.hidden = true;
    });
    eventSource.addEventListener('state', function (ev) {
      try {
        const payload = JSON.parse(ev.data);
        state.sseConnected = true;
        els.queueError.hidden = true;
        if (Array.isArray(payload.jobs)) {
          state.jobs = payload.jobs;
          renderQueue();
        }
        if (payload.system) {
          renderSystem(payload.system);
        }
      } catch (e) {}
    });
    eventSource.addEventListener('error', function () {
      setOfflineState();
    });
  }

  function bindEvents() {
    els.modeSingle.addEventListener('click', function () { setMode('single'); });
    els.modeBatch.addEventListener('click', function () { setMode('batch'); });

    els.urlInput.addEventListener('input', function () {
      showUrlError('');
      updatePlatformIndicator();
    });

    els.pasteBtn.addEventListener('click', async function () {
      try {
        if (navigator.clipboard && navigator.clipboard.readText) {
          const text = await navigator.clipboard.readText();
          if (text) {
            els.urlInput.value = text.trim();
            showUrlError('');
            updatePlatformIndicator();
            els.urlInput.focus();
            return;
          }
        }
      } catch (e) {}
      els.urlInput.focus();
      showUrlError('Clipboard read was blocked by browser permissions. Paste with Ctrl+V.');
    });

    els.clearBtn.addEventListener('click', function () {
      els.urlInput.value = '';
      showUrlError('');
      updatePlatformIndicator();
      els.urlInput.focus();
    });

    els.batchClearBtn.addEventListener('click', function () {
      els.batchInput.value = '';
      showUrlError('');
      els.batchInput.focus();
    });

    document.querySelectorAll('.seg-btn').forEach(function (btn) {
      btn.addEventListener('click', function () {
        state.segments = Number(btn.getAttribute('data-segments')) || 8;
        document.querySelectorAll('.seg-btn').forEach(function (b) {
          const active = b === btn;
          b.classList.toggle('is-selected', active);
          b.setAttribute('aria-checked', String(active));
        });
      });
    });

    const tabButtons = Array.from(document.querySelectorAll('.format-tabs [role="tab"]'));
    tabButtons.forEach(function (tab, idx) {
      tab.addEventListener('click', function () {
        state.activeCategory = tab.getAttribute('data-category');
        tabButtons.forEach(function (t) {
          const sel = t === tab;
          t.setAttribute('aria-selected', String(sel));
          t.setAttribute('tabindex', sel ? '0' : '-1');
        });
        renderFormats();
      });
      tab.addEventListener('keydown', function (e) {
        if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
          e.preventDefault();
          const dir = e.key === 'ArrowRight' ? 1 : -1;
          const next = tabButtons[(idx + dir + tabButtons.length) % tabButtons.length];
          next.focus();
          next.click();
        }
      });
    });

    els.captureForm.addEventListener('submit', async function (e) {
      e.preventDefault();
      if (state.mode === 'single') {
        const url = els.urlInput.value.trim();
        if (!url) {
          showUrlError('Enter a YouTube, Instagram, TikTok, or Threads URL.');
          return;
        }
        if (!detectPlatform(url)) {
          showUrlError('Enter a valid URL from YouTube, Instagram, TikTok, or Threads.');
          return;
        }
        await probeSingleUrl(url);
        return;
      }

      const lines = els.batchInput.value
        .split(/\r?\n/)
        .map(function (s) { return s.trim(); })
        .filter(Boolean);
      if (lines.length === 0) {
        showUrlError('Paste at least one URL to queue a batch.');
        return;
      }
      if (lines.length > 25) {
        showUrlError('Batch limit is 25 URLs per submission.');
        return;
      }
      const invalid = lines.find(function (u) { return !detectPlatform(u); });
      if (invalid) {
        showUrlError('Unsupported URL in batch: ' + invalid);
        return;
      }
      showUrlError('');
      els.primaryActionBtn.disabled = true;
      try {
        await enqueueDownload(lines, els.quickPresetSelect.value);
        els.batchInput.value = '';
      } catch (err) {
        showUrlError(err.message);
      } finally {
        els.primaryActionBtn.disabled = false;
      }
    });

    els.quickDownloadBtn.addEventListener('click', async function () {
      const url = els.urlInput.value.trim();
      if (!url || !detectPlatform(url)) {
        showUrlError('Enter a valid YouTube, Instagram, TikTok, or Threads URL.');
        return;
      }
      showUrlError('');
      els.quickDownloadBtn.disabled = true;
      try {
        await enqueueDownload([url], els.quickPresetSelect.value);
      } catch (err) {
        showUrlError(err.message);
      } finally {
        els.quickDownloadBtn.disabled = false;
      }
    });

    els.startDownloadBtn.addEventListener('click', async function () {
      if (!state.probeData) return;
      els.startDownloadBtn.disabled = true;
      try {
        await enqueueDownload([state.probeData.url], state.selectedPreset);
      } catch (err) {
        setInspectorState('error', err.message);
      } finally {
        els.startDownloadBtn.disabled = false;
      }
    });

    els.inspectorDismiss.addEventListener('click', function () {
      state.probeData = null;
      setInspectorState('empty');
    });

    els.inspectorRetryBtn.addEventListener('click', function () {
      const url = els.urlInput.value.trim();
      if (url) {
        probeSingleUrl(url);
      }
    });

    document.addEventListener('keydown', function (e) {
      if (e.key === 'Escape' && !els.inspectorLoaded.hidden) {
        state.probeData = null;
        setInspectorState('empty');
      }
    });

    document.querySelectorAll('.filter-btn').forEach(function (btn) {
      btn.addEventListener('click', function () {
        state.filter = btn.getAttribute('data-filter') || 'all';
        document.querySelectorAll('.filter-btn').forEach(function (b) {
          const active = b === btn;
          b.classList.toggle('is-active', active);
          b.setAttribute('aria-pressed', String(active));
        });
        renderQueue();
      });
    });

    els.clearCompletedBtn.addEventListener('click', async function () {
      try {
        await fetch('/api/jobs/clear-completed', { method: 'POST' });
        await refreshJobs();
      } catch (e) {}
    });

    els.queueReconnectBtn.addEventListener('click', function () {
      refreshJobs();
      connectEvents();
    });
  }

  initTheme();
  bindEvents();
  refreshJobs();
  connectEvents();
})();
