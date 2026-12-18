(function () {
    'use strict';

    const F = window.Fisb;
    const decoder = new F.Decoder();
    const log = document.querySelector('#event-log');
    const template = document.querySelector('#event-template');
    const typeFilter = document.querySelector('#type-filter');
    const search = document.querySelector('#search');
    const pauseButton = document.querySelector('#pause');
    const MAX_EVENTS = 100;
    const MAX_RSSI_POINTS_PER_STATION = 3000;
    const MAX_EVENT_DETAIL_CHARS = 6000;
    const MAX_EVENT_SEARCH_CHARS = 1000;
    const MEMORY_SOFT_CAP_BYTES = 128 * 1024 * 1024;
    const MEMORY_LIMITS = { texts: 400, reports: 600, crl: 150, segments: 75, gridBlocks: 1000, alertStates: 150 };
    let replaying = true;
    let paused = false;
    const pausedRows = [];
    let pendingState = null;
    let receivedMs = 0;
    const rssiSeries = new Map();
    const RSSI_RETENTION_MS = 60 * 60 * 1000;
    const OUTAGE_GAP_MS = 5000;
    let rssiWindowMs = 15 * 60 * 1000;
    let rssiPaused = false;
    let chartFrame = null;
    let receiverPosition = null;
    let currentDetail = null;
    let stationTableSort = { key: 'rate', direction: -1 };
    const eventHistory = [];
    const repeatHistory = [];
    let activeStationLabel = '';
    let lastRepeatedCount = 0;
    const sessionStartedMs = Date.now();
    let streamOpens = 0, streamReconnects = 0, streamBytes = 0, replayStartedMs = Date.now(), replayDurationMs = 0;
    let connectionLostMs = 0, reconnectAttempts = 0;
    let memoryPurgeRuns = 0, memoryPurgedItems = 0, lastMemoryPurgeMs = 0;
    let lastStateRenderMs = 0;
    const PREFERENCES_KEY = 'fisbConsolePreferences';
    let preferences;
    try { preferences = JSON.parse(localStorage.getItem(PREFERENCES_KEY) || '{}'); } catch (_) { preferences = {}; }
    const viewParams = new URLSearchParams(location.search);
    if (viewParams.has('q')) preferences.search = viewParams.get('q');
    if (viewParams.has('eventType')) preferences.eventType = viewParams.get('eventType');
    if (viewParams.has('sort')) preferences.stateSort = viewParams.get('sort');
    if (viewParams.has('rssiWindow')) preferences.rssiWindowMinutes = Number(viewParams.get('rssiWindow'));
    if (viewParams.has('sharedScale')) preferences.rssiSharedScale = viewParams.get('sharedScale') === '1';
    if (viewParams.has('histogram')) preferences.rssiHistogram = viewParams.get('histogram') === '1';
    const requestedDetailKey = viewParams.get('detail');
    let requestedDetailOpened = false;
    preferences.watchlist ||= [];
    preferences.alertRules = Object.assign({ flightCategory: true, runway: true, sigmetRadiusNm: 100, stationSeconds: 30, rssiDbfs: -45 }, preferences.alertRules);
    const currentWatchItems = new Map();
    const alerts = [], activeAlertStates = new Set(), metarCategories = new Map();
    let alertAudioContext = null;

    const byId = (id) => document.getElementById(id);
    const time = (value) => value ? new Date(value).toLocaleTimeString([], { hour12: false }) : '—';
    const dateTime = (value) => value ? new Date(value).toLocaleString([], { hour12: false }) : '—';
    const json = (value) => JSON.stringify(value, (key, item) => {
        if (item instanceof Set) return [...item];
        if (item instanceof Map) return Object.fromEntries(item);
        if (item instanceof Uint8Array) return `[${item.length} bytes]`;
        return item;
    }, 2);
    const productName = (id) => F.PRODUCT_NAMES[id] || `Product ${id}`;
    const savePreferences = () => localStorage.setItem(PREFERENCES_KEY, JSON.stringify(preferences));

    function trimMap(map, maximum, timestamp) {
        if (map.size <= maximum) return 0;
        const remove = map.size - maximum;
        [...map.entries()].sort((a, b) => timestamp(a[1]) - timestamp(b[1])).slice(0, remove).forEach(([key]) => map.delete(key));
        return remove;
    }
    function enforceMemoryLimits() {
        const heap = performance.memory && performance.memory.usedJSHeapSize || 0;
        const factor = heap > MEMORY_SOFT_CAP_BYTES ? .5 : 1;
        let purged = 0;
        const limit = (name) => Math.max(1, Math.floor(MEMORY_LIMITS[name] * factor));
        purged += trimMap(decoder.texts, limit('texts'), (item) => item.rxMs || item.timeMs || 0);
        purged += trimMap(decoder.reports, limit('reports'), (item) => item.rxMs || 0);
        purged += trimMap(decoder.crl, limit('crl'), (item) => item.rxMs || 0);
        purged += trimMap(decoder.segments, limit('segments'), (item) => item.expiresMs || 0);
        for (const blocks of decoder.grids.values()) purged += trimMap(blocks, limit('gridBlocks'), (item) => item.rxMs || item.timeMs || 0);
        const pointLimit = Math.max(1000, Math.floor(MAX_RSSI_POINTS_PER_STATION * factor));
        for (const series of rssiSeries.values()) { const remove = Math.max(0, series.points.length - pointLimit); if (remove) { series.points.splice(0, remove); purged += remove; } }
        const stateLimit = limit('alertStates'); while (activeAlertStates.size > stateLimit) { activeAlertStates.delete(activeAlertStates.values().next().value); purged++; }
        if (heap > MEMORY_SOFT_CAP_BYTES) {
            while (log.children.length > 100) { log.lastElementChild.remove(); purged++; }
            if (pausedRows.length > 100) { purged += pausedRows.length - 100; pausedRows.splice(0, pausedRows.length - 100); }
            if (alerts.length > 30) { purged += alerts.length - 30; alerts.length = 30; renderAlerts(); }
        }
        if (purged) { memoryPurgeRuns++; memoryPurgedItems += purged; lastMemoryPurgeMs = Date.now(); scheduleState(); }
    }
    function applyDisplayPreferences() {
        document.body.classList.toggle('compact', preferences.density === 'compact');
        document.body.classList.toggle('high-contrast', !!preferences.highContrast);
        document.body.classList.toggle('color-safe', !!preferences.colorSafe);
        document.body.classList.toggle('reduce-motion', !!preferences.reduceMotion);
        document.body.classList.toggle('mobile-focus', !!preferences.mobileFocus);
    }

    function distanceAndBearing(from, to) {
        if (!from || !to) return '';
        const radians = (degrees) => degrees * Math.PI / 180;
        const lat1 = radians(from[0]), lat2 = radians(to[0]), deltaLat = lat2 - lat1, deltaLon = radians(to[1] - from[1]);
        const a = Math.sin(deltaLat / 2) ** 2 + Math.cos(lat1) * Math.cos(lat2) * Math.sin(deltaLon / 2) ** 2;
        const distanceNm = 3440.065 * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1 - a));
        const y = Math.sin(deltaLon) * Math.cos(lat2);
        const x = Math.cos(lat1) * Math.sin(lat2) - Math.sin(lat1) * Math.cos(lat2) * Math.cos(deltaLon);
        const bearing = (Math.atan2(y, x) * 180 / Math.PI + 360) % 360;
        return `${distanceNm.toFixed(1)} NM · ${bearing.toFixed(0).padStart(3, '0')}°`;
    }
    function distanceNm(from, to) {
        if (!from || !to) return Infinity;
        const radians = (degrees) => degrees * Math.PI / 180, lat1 = radians(from[0]), lat2 = radians(to[0]), dLat = lat2 - lat1, dLon = radians(to[1] - from[1]);
        const a = Math.sin(dLat / 2) ** 2 + Math.cos(lat1) * Math.cos(lat2) * Math.sin(dLon / 2) ** 2;
        return 3440.065 * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1 - a));
    }

    function stationLabel(station) {
        const position = [station.lat, station.lon];
        const nearest = F.nearestStation(position);
        const vicinity = nearest ? ` near ${nearest.id}` : '';
        return `Site ${station.tisbSiteId}${vicinity} · ${station.lat.toFixed(4)}, ${station.lon.toFixed(4)}`;
    }

    function stationHealth(station, nowMs) {
        const series = rssiSeries.get(station.key);
        const recent = series ? series.points.filter((point) => point.time >= nowMs - 60000).length : 0;
        const rate = recent / 60;
        const age = Math.max(0, nowMs - station.rxMs) / 1000;
        const state = age <= 5 && rate >= 0.5 ? 'healthy' : age <= 30 ? 'intermittent' : 'offline';
        return { state, age, rate, reception: Math.min(100, rate * 100) };
    }

    function stationCoverage(station) {
        return Object.entries(station.products || {}).sort((a, b) => b[1] - a[1]).map(([id, count]) => {
            const last = station.productRxMs && station.productRxMs[id];
            return `${productName(+id)}: ${count.toLocaleString()} · last ${dateTime(last)}`;
        }).join('\n') || 'No decoded products yet';
    }

    function renderStationComparison(stations) {
        const now = Date.now();
        const rows = stations.map((station) => {
            const health = stationHealth(station, now), series = rssiSeries.get(station.key), points = series ? series.points.filter((point) => point.time >= now - rssiWindowMs) : [];
            const values = points.map((point) => point.value).sort((a, b) => a - b), median = values.length ? values[Math.floor((values.length - 1) / 2)] : null;
            const range = receiverPosition ? distanceAndBearing(receiverPosition, [station.lat, station.lon]) : '—';
            return { station: stationLabel(station), distance: range, health: health.state, age: health.age, rate: health.rate, rssi: median, packets: points.length, frames: station.frames || 0, errors: station.errors || 0, products: Object.values(station.products || {}).reduce((sum, count) => sum + count, 0) };
        });
        rows.sort((a, b) => {
            const left = a[stationTableSort.key], right = b[stationTableSort.key];
            return stationTableSort.direction * (typeof left === 'string' ? left.localeCompare(right) : (left ?? -Infinity) - (right ?? -Infinity));
        });
        const body = byId('station-table').tBodies[0]; body.replaceChildren(...rows.map((row) => {
            const tr = document.createElement('tr');
            const cells = [row.station, row.distance, row.health, `${row.age.toFixed(1)}s`, `${row.rate.toFixed(2)} pkt/s`, row.rssi == null ? '—' : `${row.rssi.toFixed(1)} dBFS`, row.packets.toLocaleString(), row.frames.toLocaleString(), row.errors.toLocaleString(), row.products.toLocaleString()];
            cells.forEach((value) => { const td = document.createElement('td'); td.textContent = value; tr.appendChild(td); }); return tr;
        }));
    }
    function renderCoverageMap(stations) {
        const canvas = byId('coverage-map'), rect = canvas.getBoundingClientRect(), ratio = Math.min(window.devicePixelRatio || 1, 1.25);
        canvas.width = Math.max(1, Math.round(rect.width * ratio)); canvas.height = Math.max(1, Math.round(rect.height * ratio));
        const context = canvas.getContext('2d'); context.scale(ratio, ratio); context.clearRect(0, 0, rect.width, rect.height);
        if (!receiverPosition) { context.fillStyle = '#9fb0cf'; context.fillText('Waiting for receiver position…', 20, 30); return; }
        const center = [rect.width / 2, rect.height / 2], ranges = stations.map((station) => distanceNm(receiverPosition, [station.lat, station.lon]));
        const maximumNm = Math.max(100, Math.ceil(Math.max(0, ...ranges) / 25) * 25 + 25), radius = Math.max(20, Math.min(rect.width, rect.height) / 2 - 35), scale = radius / maximumNm;
        context.font = '11px system-ui,sans-serif'; context.textAlign = 'center'; context.textBaseline = 'middle';
        context.strokeStyle = '#29446f'; context.fillStyle = '#7f94b8'; context.lineWidth = 1;
        const ringStep = maximumNm <= 100 ? 25 : maximumNm <= 250 ? 50 : 100;
        for (let ring = ringStep; ring <= maximumNm; ring += ringStep) { context.beginPath(); context.arc(center[0], center[1], ring * scale, 0, Math.PI * 2); context.stroke(); context.fillText(`${ring} NM`, center[0], center[1] - ring * scale + 10); }
        context.strokeStyle = '#20365c'; context.beginPath(); context.moveTo(center[0], center[1] - radius); context.lineTo(center[0], center[1] + radius); context.moveTo(center[0] - radius, center[1]); context.lineTo(center[0] + radius, center[1]); context.stroke();
        context.fillStyle = '#fff'; context.beginPath(); context.arc(center[0], center[1], 6, 0, Math.PI * 2); context.fill(); context.fillText('Receiver', center[0], center[1] + 18);
        stations.forEach((station, index) => {
            const latScale = 60, lonScale = 60 * Math.cos(receiverPosition[0] * Math.PI / 180), north = (station.lat - receiverPosition[0]) * latScale, east = (station.lon - receiverPosition[1]) * lonScale;
            const x = center[0] + east * scale, y = center[1] - north * scale, health = stationHealth(station, Date.now());
            context.strokeStyle = '#38547e'; context.beginPath(); context.moveTo(center[0], center[1]); context.lineTo(x, y); context.stroke();
            context.fillStyle = health.state === 'healthy' ? '#49d17d' : health.state === 'intermittent' ? '#ffc857' : '#ff6678'; context.beginPath(); context.arc(x, y, 7, 0, Math.PI * 2); context.fill();
            context.textAlign = x > center[0] ? 'left' : 'right'; context.fillStyle = '#edf4ff'; context.fillText(`Site ${station.tisbSiteId} · ${station.rssiDbm == null ? 'RSSI —' : `${station.rssiDbm.toFixed(1)} dBFS`}`, x + (x > center[0] ? 11 : -11), y + (index % 2 ? 9 : -9));
        });
    }

    function metarSummary(item) {
        const text = item.text || '';
        const wind = /\b(\d{3}|VRB)(\d{2,3})(G\d{2,3})?KT\b/.exec(text);
        const visibility = /\b(M)?(?:(\d+) )?(\d+)?(?:\/(\d+))?SM\b/.exec(text);
        const ceilingMatches = [...text.matchAll(/\b(BKN|OVC|VV)(\d{3})\b/g)];
        const ceiling = ceilingMatches.sort((a, b) => +a[2] - +b[2])[0];
        const temperature = /\b(M?\d{2})\/(M?\d{2})\b/.exec(text);
        const altimeter = /\bA(\d{4})\b/.exec(text);
        const weather = [...text.matchAll(/(?:^| )(-|\+)?(VC)?(MI|PR|BC|DR|BL|SH|TS|FZ)?(DZ|RA|SN|SG|IC|PL|GR|GS|UP|BR|FG|FU|VA|DU|SA|HZ|PY|PO|SQ|FC|SS|DS)(?= |$)/g)].map((match) => match[0].trim());
        const signed = (value) => value ? (value.startsWith('M') ? -Number(value.slice(1)) : Number(value)) : null;
        let visibilitySm = null;
        if (visibility) visibilitySm = (visibility[2] ? +visibility[2] : 0) + (visibility[3] ? visibility[4] ? +visibility[3] / +visibility[4] : +visibility[3] : 0);
        return [
            `Flight category: ${item.category || 'Unknown'}`,
            `Wind: ${wind ? `${wind[1]}° at ${+wind[2]} kt${wind[3] ? `, gusting ${+wind[3].slice(1)} kt` : ''}` : 'Not reported'}`,
            `Visibility: ${visibility ? `${visibility[1] ? 'less than ' : ''}${visibilitySm} statute mi` : 'Not reported'}`,
            `Ceiling: ${ceiling ? `${ceiling[1]} at ${+ceiling[2] * 100} ft AGL` : /\b(CLR|SKC)\b/.test(text) ? 'Clear' : 'No ceiling reported'}`,
            `Temperature / dew point: ${temperature ? `${signed(temperature[1])}°C / ${signed(temperature[2])}°C` : 'Not reported'}`,
            `Altimeter: ${altimeter ? `${(+altimeter[1] / 100).toFixed(2)} inHg` : 'Not reported'}`,
            `Weather: ${weather.length ? weather.join(', ') : 'None reported'}`,
        ].join('\n');
    }

    function tafStateItem(item) {
        const node = stateItem(`TAF ${item.id || ''}`, `${dateTime(item.timeMs)} · expires ${dateTime(item.expiresMs)}`, item.text, item);
        const text = item.text || '';
        const validity = /\b(\d{4}\/\d{4})\b/.exec(text);
        const changes = [...text.matchAll(/\b(FM\d{6}|TEMPO\s+\d{4}\/\d{4}|PROB\d{2}(?:\s+TEMPO)?\s+\d{4}\/\d{4})\b/g)];
        const groups = [];
        if (validity) groups.push({ label: 'BASE', period: validity[1], detail: text.slice(validity.index + validity[0].length, changes[0] ? changes[0].index : text.length).trim() });
        changes.forEach((match, index) => groups.push({
            label: match[1].startsWith('FM') ? 'FROM' : match[1].startsWith('TEMPO') ? 'TEMPORARY' : match[1].split(/\s/)[0],
            period: match[1].replace(/^FM/, '').replace(/^TEMPO\s+/, '').replace(/^PROB\d{2}(?:\s+TEMPO)?\s+/, ''),
            detail: text.slice(match.index + match[0].length, changes[index + 1] ? changes[index + 1].index : text.length).trim(),
        }));
        if (groups.length) {
            const timeline = document.createElement('div'); timeline.className = 'taf-timeline';
            for (const group of groups) {
                const period = document.createElement('div'); period.className = `taf-period ${group.label.toLowerCase()}`;
                const heading = document.createElement('strong'); heading.textContent = `${group.label} · ${group.period}`;
                const detail = document.createElement('span'); detail.textContent = group.detail || 'No additional conditions';
                period.append(heading, detail); timeline.appendChild(period);
            }
            const body = node.querySelector('.state-summary,pre,.raw-disclosure');
            if (body) body.before(timeline); else node.appendChild(timeline);
        }
        return node;
    }

    function notamCategory(text) {
        const value = String(text || '').toUpperCase();
        const closures = F.notamClosureTypes(value);
        if (closures.length === 1) return closures[0];
        if (closures.length > 1) return 'Runway / taxiway';
        if (/\b(RWY|RUNWAY)\b/.test(value)) return 'Runway';
        if (/\b(TWY|TAXIWAY|APRON|RAMP)\b/.test(value)) return 'Taxiway';
        if (/\b(LGT|LIGHT|PAPI|VASI|REIL|MALSR|ALS)\b/.test(value)) return 'Lighting';
        if (/\b(VOR|VORTAC|TACAN|NDB|ILS|LOC|DME|NAV)\b/.test(value)) return 'Navigation';
        if (/\b(COM|FREQ|ATIS|AWOS|ASOS|RDO|RADIO)\b/.test(value)) return 'Communications';
        if (/\b(OBST|TOWER|CRANE|WIND TURBINE)\b/.test(value)) return 'Obstacle';
        if (/\b(TFR|AIRSPACE|SECURITY|SPECIAL SECURITY|RESTRICTED)\b/.test(value)) return 'Airspace / security';
        return 'General';
    }

    function notamStateItem(item) {
        const category = notamCategory(item.text);
        const node = stateItem(`${item.product || productName(item.productId)} ${item.location || ''}`, `#${item.year}/${item.number} · ${item.shapes.length} graphic record(s) · expires ${dateTime(item.expiresMs)}`, item.text, item);
        const badge = document.createElement('span'); badge.className = `notam-badge ${category.toLowerCase().replace(/[^a-z]+/g, '-')}`; badge.textContent = category; node.querySelector('b').append(' ', badge);
        return node;
    }

    function advisoryStateItem(item) {
        const node = stateItem(`${item.product || productName(item.productId)} ${item.location || ''}`, `#${item.year}/${item.number} · ${item.shapes.length} graphic record(s) · expires ${dateTime(item.expiresMs)}`, item.text, item);
        const periods = [];
        for (const outline of F.reportOutlines(item)) for (const pair of outline.times || []) {
            const key = `${pair[0] || 0}/${pair[1] || 0}`;
            if (!periods.some((period) => period.key === key)) periods.push({ key, start: pair[0], stop: pair[1] });
        }
        if (!periods.length && item.rxMs && item.expiresMs) periods.push({ start: item.rxMs, stop: item.expiresMs });
        if (periods.length) {
            const timeline = document.createElement('div'); timeline.className = 'advisory-timeline';
            const now = Date.now();
            periods.sort((a, b) => (a.start || 0) - (b.start || 0)).forEach((period) => {
                const state = period.start && now < period.start ? 'upcoming' : period.stop && now >= period.stop ? 'ended' : 'active';
                const block = document.createElement('div'); block.className = `advisory-period ${state}`;
                const label = document.createElement('strong'); label.textContent = state;
                const dates = document.createElement('span'); dates.textContent = `${dateTime(period.start)} → ${dateTime(period.stop)}`;
                block.append(label, dates); timeline.appendChild(block);
            });
            const body = node.querySelector('pre');
            if (body) body.before(timeline); else node.appendChild(timeline);
        }
        return node;
    }

    function summary(kind, item) {
        if (kind === 'station') return `${item.lat.toFixed(4)}, ${item.lon.toFixed(4)} · ${item.uplinks} uplinks`;
        if (kind === 'text') return `${item.kind} ${item.id || ''} · ${(item.text || '').replace(/\s+/g, ' ').slice(0, 180)}`;
        if (kind === 'report') return `${item.product || productName(item.productId)} ${item.location || ''} · ${(item.text || '').replace(/\s+/g, ' ').slice(0, 180) || `${item.shapes.length} graphic record(s)`}`;
        if (kind === 'grid') return `${productName(item.productId)} · ${dateTime(item.timeMs)}`;
        if (kind === 'crl') return `${productName(item.productId)} current report list · ${item.reports.length} entries`;
        if (kind === 'expire') return item ? `${item.product || item.kind || item.key || 'item'} expired` : 'Expired products removed';
        return String(kind);
    }

    function addEvent(kind, item, timestamp) {
        if (!replaying) eventHistory.push({ time: timestamp || Date.now(), kind: item && (item.product || item.kind) || kind, change: item && item.changeType || kind, station: activeStationLabel || 'Unknown station' });
        const row = template.content.firstElementChild.cloneNode(true);
        row.dataset.kind = kind;
        const serialized = json(item);
        row.dataset.search = `${kind} ${summary(kind, item)} ${serialized.slice(0, MAX_EVENT_SEARCH_CHARS)}`.toLowerCase();
        if (!replaying) row.classList.add('live');
        row.querySelector('time').textContent = time(timestamp || Date.now());
        row.querySelector('.phase').textContent = replaying ? 'REPLAY' : 'LIVE';
        row.querySelector('.kind').textContent = kind;
        row.querySelector('.change').textContent = item && item.changeType || '';
        if (item && item.changeType) row.classList.add(`change-${item.changeType}`);
        row.querySelector('.summary').textContent = summary(kind, item);
        row.querySelector('pre').textContent = serialized.length > MAX_EVENT_DETAIL_CHARS ? `${serialized.slice(0, MAX_EVENT_DETAIL_CHARS)}\n… detail truncated to protect tab memory` : serialized;
        if (paused) {
            pausedRows.push(row);
            while (pausedRows.length > MAX_EVENTS) pausedRows.shift();
            updatePauseControls();
            return;
        }
        log.prepend(row);
        while (log.children.length > MAX_EVENTS) log.lastElementChild.remove();
        applyFilter(row);
    }

    function applyFilter(row) {
        const kind = typeFilter.value.toLowerCase();
        const term = search.value.trim().toLowerCase();
        row.hidden = (kind !== 'all' && row.dataset.kind !== kind) || (term && !row.dataset.search.includes(term));
    }
    function filterAll() { [...log.children].forEach(applyFilter); }
    function renderEventRates() {
        const now = Date.now(), cutoff = now - 60000;
        while (eventHistory.length && eventHistory[0].time < cutoff) eventHistory.shift();
        const repeated = decoder.stats.dispositions.repeated;
        if (repeated > lastRepeatedCount) repeatHistory.push({ time: now, count: repeated - lastRepeatedCount });
        lastRepeatedCount = repeated;
        while (repeatHistory.length && repeatHistory[0].time < cutoff) repeatHistory.shift();
        const groups = [];
        const addGroups = (label, key) => {
            const counts = new Map(); eventHistory.forEach((event) => counts.set(event[key], (counts.get(event[key]) || 0) + 1));
            [...counts].sort((a, b) => b[1] - a[1]).slice(0, 8).forEach(([name, count]) => groups.push([`${label}: ${name}`, count]));
        };
        groups.push(['Live decoded', eventHistory.length]);
        addGroups('Type', 'kind'); addGroups('Station', 'station'); addGroups('Change', 'change');
        groups.push(['Repeated', repeatHistory.reduce((sum, item) => sum + item.count, 0)]);
        byId('event-rates').replaceChildren(...groups.map(([label, count]) => { const chip = document.createElement('span'); chip.className = 'rate-chip'; chip.textContent = `${label} `; const strong = document.createElement('strong'); strong.textContent = `${count}/min`; chip.appendChild(strong); return chip; }));
    }
    function formatDuration(milliseconds) {
        const seconds = Math.max(0, Math.floor(milliseconds / 1000)), hours = Math.floor(seconds / 3600), minutes = Math.floor(seconds % 3600 / 60);
        return `${hours}h ${minutes}m ${seconds % 60}s`;
    }
    function renderSessionMetrics() {
        const heap = performance.memory && performance.memory.usedJSHeapSize;
        const metrics = [
            ['Console uptime', formatDuration(Date.now() - sessionStartedMs)], ['SSE opens', streamOpens.toLocaleString()], ['Reconnects', streamReconnects.toLocaleString()],
            ['Replay duration', replayDurationMs ? `${(replayDurationMs / 1000).toFixed(1)}s` : replaying ? 'In progress' : '—'], ['Stream received', `${(streamBytes / 1048576).toFixed(2)} MiB`],
            ['Text products', decoder.texts.size.toLocaleString()], ['Advisories', decoder.reports.size.toLocaleString()], ['CRLs', decoder.crl.size.toLocaleString()],
            ['Grid blocks', [...decoder.grids.values()].reduce((sum, blocks) => sum + blocks.size, 0).toLocaleString()], ['Pending segments', decoder.segments.size.toLocaleString()],
            ['Buffered events', pausedRows.length.toLocaleString()], ['Browser heap', heap ? `${(heap / 1048576).toFixed(1)} MiB / ${MEMORY_SOFT_CAP_BYTES / 1048576} MiB soft cap` : 'Unavailable'],
            ['Memory purges', `${memoryPurgeRuns} runs · ${memoryPurgedItems.toLocaleString()} items`], ['Last memory purge', lastMemoryPurgeMs ? time(lastMemoryPurgeMs) : 'Not needed'],
        ];
        byId('session-metrics').replaceChildren(...metrics.map(([label, value]) => { const item = document.createElement('div'); item.className = 'session-metric'; const span = document.createElement('span'); span.textContent = label; const strong = document.createElement('strong'); strong.textContent = value; item.append(span, strong); return item; }));
    }
    function renderConnectionBanner() {
        const banner = byId('connection-banner');
        if (!connectionLostMs) { banner.hidden = true; return; }
        banner.hidden = false;
        banner.textContent = `Live FIS-B stream unavailable for ${formatDuration(Date.now() - connectionLostMs)} · ${reconnectAttempts} reconnect attempt${reconnectAttempts === 1 ? '' : 's'} · cached decoded information remains visible`;
    }
    function download(name, type, content) {
        const link = document.createElement('a'); link.href = URL.createObjectURL(new Blob([content], { type })); link.download = name; link.click(); setTimeout(() => URL.revokeObjectURL(link.href), 1000);
    }
    const csvCell = (value) => `"${String(value == null ? '' : value).replace(/"/g, '""')}"`;
    function exportData(kind) {
        const stamp = new Date().toISOString().replace(/[:.]/g, '-');
        if (kind === 'state-json') {
            const grids = Object.fromEntries([...decoder.grids].map(([id, blocks]) => [id, [...blocks.values()]]));
            download(`fisb-state-${stamp}.json`, 'application/json', json({ exportedMs: Date.now(), stats: decoder.stats, texts: [...decoder.texts.values()], reports: [...decoder.reports.values()], crl: [...decoder.crl.values()], grids, stations: [...decoder.stations.values()], pendingSegments: [...decoder.segments.entries()] }));
        } else if (kind.startsWith('events-')) {
            const events = [...log.children].filter((row) => !row.hidden).map((row) => ({ time: row.querySelector('time').textContent, phase: row.querySelector('.phase').textContent, kind: row.querySelector('.kind').textContent, change: row.querySelector('.change').textContent, summary: row.querySelector('.summary').textContent, detail: row.querySelector('pre').textContent }));
            if (kind === 'events-json') download(`fisb-events-${stamp}.json`, 'application/json', JSON.stringify(events, null, 2));
            else download(`fisb-events-${stamp}.csv`, 'text/csv', ['time,phase,kind,change,summary,detail', ...events.map((event) => [event.time, event.phase, event.kind, event.change, event.summary, event.detail].map(csvCell).join(','))].join('\n'));
        } else if (kind === 'stations-csv') {
            const rows = [...decoder.stations.values()].map((station) => { const health = stationHealth(station, Date.now()); return [station.tisbSiteId, station.lat, station.lon, health.state, health.rate.toFixed(3), station.rssiDbm, station.uplinks, station.frames, station.errors, JSON.stringify(station.products || {})]; });
            download(`fisb-stations-${stamp}.csv`, 'text/csv', ['site_id,latitude,longitude,health,packets_per_second,rssi_dbfs,uplinks,frames,errors,products', ...rows.map((row) => row.map(csvCell).join(','))].join('\n'));
        } else {
            download(`fisb-diagnostics-${stamp}.json`, 'application/json', json({ exportedMs: Date.now(), uptimeMs: Date.now() - sessionStartedMs, streamOpens, streamReconnects, streamBytes, replayDurationMs, bufferedEvents: pausedRows.length, decoderStats: decoder.stats }));
        }
    }
    function updatePauseControls() {
        pauseButton.textContent = paused ? `Resume (${pausedRows.length.toLocaleString()} buffered)` : 'Pause';
        byId('jump-live').hidden = !paused;
    }
    function resumeEvents(discard) {
        paused = false;
        if (!discard) {
            const rows = pausedRows.splice(0).reverse();
            log.prepend(...rows);
            while (log.children.length > MAX_EVENTS) log.lastElementChild.remove();
            rows.forEach(applyFilter);
        } else pausedRows.length = 0;
        updatePauseControls();
    }
    function filterState() {
        const term = search.value.trim().toLowerCase();
        document.querySelectorAll('.state-list .state-item,.product-list .state-item').forEach((item) => {
            const local = item.closest('article')?.querySelector('.section-filter')?.value.trim().toLowerCase() || '';
            const text = item.textContent.toLowerCase();
            item.hidden = (!!term && !text.includes(term)) || (!!local && !text.includes(local));
        });
    }

    function decodedDetail(detail) {
        if (!detail) return 'No decoded detail available.';
        if (detail.kind === 'METAR') return metarSummary(detail);
        if (detail.kind === 'TAF') return `Forecast station: ${detail.id || 'Unknown'}\nIssued/valid time: ${dateTime(detail.timeMs)}\nExpires: ${dateTime(detail.expiresMs)}`;
        if (detail.kind === 'PIREP') return F.pirepDetails(F.parsePirep(detail.text)).map(([label, value]) => `${label}: ${value}`).join('\n');
        if (detail.productId != null && detail.number != null) return [`Product: ${detail.product || productName(detail.productId)}`, `Location: ${detail.location || 'Area/route product'}`, `Report: ${detail.year}/${detail.number}`, `Category: ${F.reportCategory(detail)}`, `Graphic records: ${(detail.shapes || []).length}`, `Received: ${dateTime(detail.rxMs)}`, `Expires: ${dateTime(detail.expiresMs)}`].join('\n');
        if (detail.tisbSiteId != null) return `${stationLabel(detail)}\n${stationCoverage(detail)}\nFrames: ${detail.frames || 0}\nDecode errors: ${detail.errors || 0}`;
        return summary(detail.kind || detail.product || 'item', detail);
    }
    function textStateItem(item) {
        const decoded = item.kind === 'PIREP' ? `${decodedDetail(item)}\n\nRaw: ${item.text}` : item.text;
        return stateItem(`${item.kind} ${item.id || ''}`, `${dateTime(item.timeMs)} · expires ${dateTime(item.expiresMs)}`, decoded, item);
    }
    function renderDetail(view) {
        document.querySelectorAll('[data-detail-view]').forEach((button) => button.classList.toggle('active', button.dataset.detailView === view));
        byId('detail-content').textContent = view === 'json' ? json(currentDetail) : view === 'original' ? (currentDetail && currentDetail.text || 'No original text is available for this item.') : view === 'changes' ? changeDetail(currentDetail) : decodedDetail(currentDetail);
    }
    function changeDetail(detail) {
        if (!detail || detail.changeType === 'new') return 'This is the first observed version in the current decoder session.';
        const sections = [];
        if (detail.previousText != null) sections.push(`PREVIOUS TEXT\n${detail.previousText || '(empty)'}\n\nCURRENT TEXT\n${detail.text || '(empty)'}`);
        if (detail.previousShapes) sections.push(`PREVIOUS GEOMETRY\n${json(detail.previousShapes)}\n\nCURRENT GEOMETRY\n${json(detail.shapes || [])}`);
        return sections.join('\n\n') || 'No prior version was retained for this item.';
    }
    function openDetail(title, detail) {
        currentDetail = detail;
        const key = watchKey(detail); if (key) { const url = new URL(location.href); url.searchParams.set('detail', key); history.replaceState(null, '', url); }
        byId('detail-title').textContent = title;
        renderDetail('decoded');
        byId('detail-dialog').showModal();
    }
    function detailPosition(detail) {
        if (!detail) return null;
        if (Number.isFinite(detail.lat) && Number.isFinite(detail.lon)) return [detail.lat, detail.lon];
        if (detail.kind === 'PIREP') return F.pirepPosition(F.parsePirep(detail.text), decoder);
        if (detail.id) return F.stationPosition(detail.id, decoder);
        if (detail.location) return F.stationPosition(detail.location, decoder);
        const outline = detail.shapes && F.reportOutlines(detail)[0];
        return outline && (outline.center || outline.points && outline.points[0]) || null;
    }
    function mapFeatureKey(detail) {
        if (!detail) return '';
        if (detail.tisbSiteId != null && detail.key) return `station:${detail.key}`;
        return detail.key || '';
    }
    function stateItem(title, meta, body, detail) {
        const item = document.createElement('div');
        item.className = 'state-item';
        item.dataset.title = title.toLowerCase();
        item.dataset.received = detail && (detail.rxMs || detail.timeMs) || 0;
        item.dataset.expires = detail && detail.expiresMs || Number.MAX_SAFE_INTEGER;
        const heading = document.createElement('b'); heading.textContent = title; item.appendChild(heading);
        const key = watchKey(detail);
        if (key) {
            let watched = currentWatchItems.get(key);
            if (!watched) { watched = { key, title: key.startsWith('airport:') ? `${detail.id} weather` : title, items: [] }; currentWatchItems.set(key, watched); }
            watched.items.push({ title, meta, detail });
            const pin = document.createElement('button'); pin.type = 'button'; pin.className = 'pin-button'; pin.textContent = preferences.watchlist.includes(key) ? 'Pinned' : 'Pin';
            pin.addEventListener('click', (event) => { event.stopPropagation(); toggleWatch(key); }); heading.appendChild(pin);
        }
        if (detail && detail.expiresMs && !detail.tisbSiteId) {
            const now = Date.now(), age = now - (detail.rxMs || detail.timeMs || now), remaining = detail.expiresMs - now;
            const freshness = remaining <= 15 * 60000 ? 'expires-soon' : age >= 30 * 60000 || remaining <= 30 * 60000 ? 'aging' : 'fresh';
            const badge = document.createElement('span'); badge.className = `freshness-badge ${freshness}`; badge.textContent = freshness.replace('-', ' '); heading.append(' ', badge);
        }
        if (meta) { const small = document.createElement('small'); small.textContent = meta; item.appendChild(small); }
        if (body) {
            const raw = detail && String(detail.text || '').trim();
            let visible = String(body).trim();
            const rawMarker = visible.indexOf('\n\nRaw:');
            if (rawMarker >= 0) visible = visible.slice(0, rawMarker).trim();
            if (raw && visible === raw) visible = raw.length > 320 ? `${raw.slice(0, 320).trim()}…` : raw;
            if (raw && detail.kind === 'TAF') visible = '';
            if (visible) { const content = document.createElement(raw ? 'div' : 'pre'); content.className = raw ? 'state-summary' : ''; content.textContent = visible; item.appendChild(content); }
            if (raw) {
                const disclosure = document.createElement('details'); disclosure.className = 'raw-disclosure';
                const summary = document.createElement('summary'); summary.textContent = 'View original transmission';
                const original = document.createElement('pre'); original.textContent = raw;
                disclosure.append(summary, original);
                disclosure.addEventListener('click', (event) => event.stopPropagation());
                disclosure.addEventListener('keydown', (event) => event.stopPropagation());
                item.appendChild(disclosure);
            }
        }
        if (detail) {
            item.classList.add('clickable');
            item.tabIndex = 0;
            item.setAttribute('role', 'button');
            item.setAttribute('aria-label', `Open full details for ${title}`);
            item.addEventListener('click', () => openDetail(title, detail));
            item.addEventListener('keydown', (event) => { if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); openDetail(title, detail); } });
            const position = detailPosition(detail);
            if (position) {
                const featureKey = mapFeatureKey(detail), keyQuery = featureKey ? `&fisbKey=${encodeURIComponent(featureKey)}` : '';
                const link = document.createElement('a'); link.className = 'map-link'; link.textContent = 'Show on map'; link.href = `./?fisbLat=${position[0].toFixed(5)}&fisbLon=${position[1].toFixed(5)}&fisbZoom=9${keyQuery}`; link.target = '_blank';
                link.addEventListener('click', (event) => event.stopPropagation()); item.appendChild(link);
            }
        }
        return item;
    }
    function replaceList(id, items) {
        const target = byId(id);
        if (items.length) { target.replaceChildren(...items); return; }
        const empty = document.createElement('div'); empty.className = 'empty-state'; empty.textContent = 'No current, unexpired products received.'; target.replaceChildren(empty);
    }
    function watchKey(detail) {
        if (!detail) return null;
        if (detail.tisbSiteId != null && detail.key) return `station:${detail.key}`;
        if (detail.productId != null && detail.number != null) return `report:${detail.key || `${detail.productId}/${detail.year}/${detail.number}/${detail.location || ''}`}`;
        if (detail.id && /^(METAR|TAF|WINDS)$/.test(detail.kind || '')) return `airport:${detail.id}`;
        return null;
    }
    function toggleWatch(key) {
        const index = preferences.watchlist.indexOf(key);
        if (index >= 0) preferences.watchlist.splice(index, 1); else preferences.watchlist.push(key);
        savePreferences(); renderWatchlist(); scheduleState();
    }
    function renderWatchlist() {
        byId('watch-count').textContent = preferences.watchlist.length;
        if (!preferences.watchlist.length) {
            const empty = document.createElement('div'); empty.className = 'empty-state'; empty.innerHTML = '<span><strong>No pinned products</strong><br>Use Pin on an airport, station, notice, or advisory to keep it here.</span>'; byId('watchlist').replaceChildren(empty);
        } else byId('watchlist').replaceChildren(...preferences.watchlist.map((key) => {
            const current = currentWatchItems.get(key), item = document.createElement('div'); item.className = 'watch-item';
            const title = document.createElement('b'); title.textContent = current ? current.title : key.replace(/^[^:]+:/, '');
            const remove = document.createElement('button'); remove.type = 'button'; remove.className = 'watch-remove'; remove.textContent = '×'; remove.title = 'Remove from watchlist'; remove.addEventListener('click', (event) => { event.stopPropagation(); toggleWatch(key); });
            item.append(title, remove);
            if (!current) { const waiting = document.createElement('small'); waiting.textContent = 'Waiting for a current decoded product'; item.appendChild(waiting); }
            else current.items.sort((a, b) => (a.detail.kind === 'METAR' ? -1 : a.detail.kind === 'TAF' ? 1 : 0) - (b.detail.kind === 'METAR' ? -1 : b.detail.kind === 'TAF' ? 1 : 0)).forEach((entry) => {
                const product = document.createElement('button'); product.type = 'button'; product.className = 'watch-product';
                const productTitle = document.createElement('strong'); productTitle.textContent = entry.title;
                const productMeta = document.createElement('small'); productMeta.textContent = entry.meta;
                product.append(productTitle, productMeta);
                if (entry.detail.text) { const text = document.createElement('span'); text.textContent = entry.detail.text; product.appendChild(text); }
                product.addEventListener('click', () => openDetail(entry.title, entry.detail)); item.appendChild(product);
            });
            return item;
        }));
        if (requestedDetailKey && !requestedDetailOpened && currentWatchItems.has(requestedDetailKey)) { requestedDetailOpened = true; const selected = currentWatchItems.get(requestedDetailKey), entry = selected.items[0]; openDetail(entry.title, entry.detail); }
    }
    async function copyViewLink() {
        const url = new URL(location.href); url.search = '';
        if (search.value) url.searchParams.set('q', search.value);
        if (typeFilter.value !== 'all') url.searchParams.set('eventType', typeFilter.value);
        if (byId('state-sort').value !== 'newest') url.searchParams.set('sort', byId('state-sort').value);
        url.searchParams.set('rssiWindow', String(rssiWindowMs / 60000));
        if (byId('rssi-shared-scale').checked) url.searchParams.set('sharedScale', '1');
        if (byId('rssi-histogram').checked) url.searchParams.set('histogram', '1');
        const detailKey = watchKey(currentDetail); if (detailKey) url.searchParams.set('detail', detailKey);
        url.hash = location.hash;
        await navigator.clipboard.writeText(url.toString());
        const button = byId('copy-view-link'), old = button.textContent; button.textContent = 'Copied'; setTimeout(() => { button.textContent = old; }, 1500);
    }
    function raiseAlert(key, title, detail) {
        if ((preferences.alertMutedUntil || 0) > Date.now()) return;
        if (activeAlertStates.has(key)) return;
        activeAlertStates.add(key); alerts.unshift({ key, title, detail, timeMs: Date.now() }); if (alerts.length > 100) alerts.length = 100; renderAlerts();
        if (preferences.notifications && 'Notification' in window && Notification.permission === 'granted') new Notification(`FIS-B: ${title}`, { body: detail, tag: key });
        if (preferences.alertSound) playAlertSound();
    }
    function playAlertSound() {
        try {
            alertAudioContext ||= new (window.AudioContext || window.webkitAudioContext)();
            const oscillator = alertAudioContext.createOscillator(), gain = alertAudioContext.createGain(), now = alertAudioContext.currentTime;
            oscillator.frequency.value = 660; gain.gain.setValueAtTime(.0001, now); gain.gain.exponentialRampToValueAtTime(.08, now + .02); gain.gain.exponentialRampToValueAtTime(.0001, now + .18);
            oscillator.connect(gain).connect(alertAudioContext.destination); oscillator.start(now); oscillator.stop(now + .2);
        } catch (_) {}
    }
    function renderAlerts() {
        byId('alert-count').textContent = alerts.length;
        if (!alerts.length) { const empty = document.createElement('div'); empty.className = 'alert-empty'; empty.textContent = 'No alert rules have matched during this browser session.'; byId('alerts').replaceChildren(empty); return; }
        byId('alerts').replaceChildren(...alerts.map((alert) => {
            const item = document.createElement('div'); item.className = 'alert-item';
            const title = document.createElement('b'); title.textContent = `! ${alert.title}`;
            const detail = document.createElement('small'); detail.textContent = `${time(alert.timeMs)} · ${alert.detail}`;
            const acknowledge = document.createElement('button'); acknowledge.type = 'button'; acknowledge.textContent = 'Acknowledge';
            acknowledge.addEventListener('click', () => { const index = alerts.indexOf(alert); if (index >= 0) alerts.splice(index, 1); renderAlerts(); });
            item.append(title, detail, acknowledge); return item;
        }));
    }
    function evaluateProductAlert(kind, item) {
        if (!item) return;
        if (kind === 'text' && item.kind === 'METAR') {
            const previous = metarCategories.get(item.id); metarCategories.set(item.id, item.category);
            if (!replaying && preferences.alertRules.flightCategory && preferences.watchlist.includes(`airport:${item.id}`) && previous && previous !== item.category && /^(IFR|LIFR)$/.test(item.category || '')) raiseAlert(`flight:${item.id}:${item.timeMs}`, `${item.id} entered ${item.category}`, item.text);
        }
        if (replaying || kind !== 'report') return;
        const watched = item.location && preferences.watchlist.includes(`airport:${item.location}`);
        const closureTypes = F.notamClosureTypes(item.text);
        if (preferences.alertRules.runway && watched && closureTypes.length) {
            const label = closureTypes.length > 1 ? 'runway and taxiway closure' : `${closureTypes[0].toLowerCase()} closure`;
            raiseAlert(`surface-closure:${closureTypes.join('+')}:${item.key}:${item.text}`, `${item.location} ${label}`, item.text);
        }
        if (F.reportCategory(item) === 'sigmet' && preferences.alertRules.sigmetRadiusNm > 0 && receiverPosition) {
            const outline = F.reportOutlines(item)[0], position = outline && (outline.center || outline.points && outline.points[0]) || F.stationPosition(item.location, decoder);
            const range = distanceNm(receiverPosition, position);
            if (range <= preferences.alertRules.sigmetRadiusNm) raiseAlert(`sigmet:${item.key}:${item.text}`, `SIGMET within ${range.toFixed(0)} NM`, item.text || item.product);
        }
    }
    function evaluateStationAlerts() {
        if (replaying) return;
        const now = Date.now();
        for (const station of decoder.stations.values()) {
            const outageKey = `station:${station.key}:outage`, rssiKey = `station:${station.key}:rssi`, age = (now - station.rxMs) / 1000;
            if (preferences.alertRules.stationSeconds > 0 && age >= preferences.alertRules.stationSeconds) raiseAlert(outageKey, `${stationLabel(station)} unavailable`, `No uplink received for ${age.toFixed(0)} seconds`); else activeAlertStates.delete(outageKey);
            if (Number.isFinite(station.rssiDbm) && station.rssiDbm < preferences.alertRules.rssiDbfs) raiseAlert(rssiKey, `${stationLabel(station)} low RSSI`, `${station.rssiDbm.toFixed(1)} dBFS`); else activeAlertStates.delete(rssiKey);
        }
    }
    function sortState() {
        const mode = byId('state-sort').value;
        document.querySelectorAll('.state-list,.product-list').forEach((list) => {
            const items = [...list.children];
            items.sort((a, b) => mode === 'identifier' ? a.dataset.title.localeCompare(b.dataset.title) : mode === 'expires' ? +a.dataset.expires - +b.dataset.expires : +b.dataset.received - +a.dataset.received);
            list.append(...items);
        });
    }
    function installSectionFilters() {
        document.querySelectorAll('.state-grid article').forEach((article) => {
            if (article.querySelector('.section-filter')) return;
            const input = document.createElement('input'); input.className = 'section-filter'; input.type = 'search'; input.placeholder = 'Filter this section…'; input.setAttribute('aria-label', `Filter ${article.querySelector('h3').textContent.trim()}`);
            input.value = preferences.sectionFilters && preferences.sectionFilters[article.querySelector('.state-list').id] || '';
            input.addEventListener('input', () => { preferences.sectionFilters ||= {}; preferences.sectionFilters[article.querySelector('.state-list').id] = input.value; savePreferences(); filterState(); }); article.querySelector('h3').after(input);
        });
    }
    function installCollapsibles() {
        document.querySelectorAll('.state-grid article').forEach((article) => {
            const list = article.querySelector('.state-list');
            if (!list || article.querySelector('.collapse-button')) return;
            const key = `fisbConsoleCollapsed:${list.id}`;
            const button = document.createElement('button'); button.type = 'button'; button.className = 'collapse-button';
            const apply = (collapsed) => { article.classList.toggle('collapsed', collapsed); button.textContent = collapsed ? 'Show' : 'Hide'; button.setAttribute('aria-expanded', String(!collapsed)); };
            apply(localStorage.getItem(key) === '1');
            button.addEventListener('click', () => { const collapsed = !article.classList.contains('collapsed'); apply(collapsed); localStorage.setItem(key, collapsed ? '1' : '0'); });
            article.querySelector('h3').appendChild(button);
        });
    }

    function renderState() {
        pendingState = null;
        lastStateRenderMs = Date.now();
        currentWatchItems.clear();
        decoder.expire(Date.now());
        const allTexts = [...decoder.texts.values()].sort((a, b) => b.rxMs - a.rxMs);
        const metars = allTexts.filter((item) => item.kind === 'METAR');
        const tafs = allTexts.filter((item) => item.kind === 'TAF');
        const texts = allTexts.filter((item) => item.kind !== 'METAR' && item.kind !== 'TAF');
        const allReports = [...decoder.reports.values()].sort((a, b) => b.rxMs - a.rxMs);
        const securityReports = allReports.filter((item) => F.reportCategory(item) === 'national-security');
        const airmetReports = allReports.filter((item) => F.reportCategory(item) === 'airmet');
        const sigmetReports = allReports.filter((item) => F.reportCategory(item) === 'sigmet');
        const notamReports = allReports.filter((item) => F.reportCategory(item).startsWith('notam'));
        const suaReports = allReports.filter((item) => F.reportCategory(item) === 'sua');
        const reports = allReports.filter((item) => !['national-security', 'airmet', 'sigmet', 'sua'].includes(F.reportCategory(item)) && !F.reportCategory(item).startsWith('notam'));
        const grids = [];
        for (const [productId, blocks] of decoder.grids) {
            const values = [...blocks.values()];
            grids.push({
                productId,
                product: productName(productId),
                count: values.length,
                latest: Math.max(0, ...values.map((item) => item.timeMs)),
                levels: [...new Set(values.map((item) => item.altitudeFt).filter(Boolean))],
                blocks: values.map((item) => ({
                    blockNumber: item.blockNumber, scale: item.scale, south: item.south,
                    altitudeFt: item.altitudeFt || 0, timeMs: item.timeMs, rxMs: item.rxMs,
                    expiresMs: item.expiresMs, binCount: item.bins ? item.bins.length : 0,
                })),
            });
        }
        const stations = [...decoder.stations.values()].sort((a, b) => b.rxMs - a.rxMs);
        const segments = [...decoder.segments.entries()].map(([key, file]) => {
            const [productId, fileId] = key.split('/').map(Number);
            return { key, productId, product: productName(productId), fileId, received: file.parts.filter(Boolean).length, expected: file.parts.length, missing: file.parts.map((part, index) => part ? null : index + 1).filter(Boolean), expiresMs: file.expiresMs };
        }).sort((a, b) => b.expiresMs - a.expiresMs);
        const diagnostics = [
            { title: 'Segmented files', meta: `${decoder.stats.segmentFilesCompleted} completed · ${decoder.stats.segmentFilesExpired} expired incomplete`, body: `${decoder.stats.segmentParts} segments received · ${segments.length} currently pending` },
            ...Object.entries(decoder.stats.unknownProducts).map(([id, count]) => ({ title: `Unknown product ${id}`, meta: `${count} frame(s)`, body: 'Product identifier is not currently decoded.' })),
            ...Object.entries(decoder.stats.unknownFrames).map(([id, count]) => ({ title: `Unknown frame type ${id}`, meta: `${count} frame(s)`, body: 'Frame type is not a decoded FIS-B information frame.' })),
            ...stations.filter((station) => station.errors).map((station) => ({ title: `${stationLabel(station)} errors`, meta: `${station.errors} malformed frame(s)`, body: `${station.frames} total frames from this station` })),
        ];
        replaceList('metars', metars.map((item) => stateItem(`METAR ${item.id || ''}`, `${dateTime(item.timeMs)} · expires ${dateTime(item.expiresMs)}`, `${metarSummary(item)}\n\nRaw: ${item.text}`, item)));
        replaceList('tafs', tafs.map(tafStateItem));
        replaceList('texts', texts.map(textStateItem));
        replaceList('notam-reports', notamReports.map(notamStateItem));
        replaceList('sua-reports', suaReports.map((item) => stateItem(`${item.product || productName(item.productId)} ${item.location || ''}`, `#${item.year}/${item.number} · ${item.shapes.length} graphic record(s) · expires ${dateTime(item.expiresMs)}`, item.text, item)));
        replaceList('reports', reports.map(advisoryStateItem));
        replaceList('airmet-reports', airmetReports.map(advisoryStateItem));
        replaceList('sigmet-reports', sigmetReports.map(advisoryStateItem));
        replaceList('security-reports', securityReports.map((item) => stateItem('National security instruction', `NOTAM #${item.year}/${item.number} · received ${dateTime(item.rxMs)} · expires ${dateTime(item.expiresMs)}`, item.text, item)));
        replaceList('grids', grids.map((item) => stateItem(productName(item.productId), `${item.count} blocks · latest ${dateTime(item.latest)}`, item.levels.length ? `Levels: ${item.levels.map((level) => `${level} ft`).join(', ')}` : 'No altitude levels', item)));
        replaceList('stations', stations.map((item) => {
            const health = stationHealth(item, Date.now());
            const node = stateItem(stationLabel(item), `${distanceAndBearing(receiverPosition, [item.lat, item.lon])} · ${health.rate.toFixed(2)} pkt/s · ${health.reception.toFixed(0)}% of 1 Hz · last seen ${health.age.toFixed(1)}s ago`, `${item.rssiDbm == null ? 'RSSI —' : `RSSI ${item.rssiDbm} dBFS`} · ${item.frames || 0} frames · ${item.errors || 0} errors\n${stationCoverage(item)}`, item);
            const badge = document.createElement('span'); badge.className = `health-badge ${health.state}`; badge.textContent = health.state; node.querySelector('b').append(' ', badge);
            return node;
        }));
        replaceList('segments', segments.map((item) => stateItem(`${item.product} · file ${item.fileId}`, `${item.received}/${item.expected} segments received · expires ${dateTime(item.expiresMs)}`, `Missing: ${item.missing.join(', ') || 'none'}`, item)));
        replaceList('diagnostics-list', diagnostics.map((item) => stateItem(item.title, item.meta, item.body, item)));
        byId('metar-count').textContent = metars.length;
        byId('taf-count').textContent = tafs.length;
        byId('text-count').textContent = texts.length;
        byId('notam-count').textContent = notamReports.length;
        byId('sua-count').textContent = suaReports.length;
        byId('report-count').textContent = reports.length;
        byId('airmet-count').textContent = airmetReports.length;
        byId('sigmet-count').textContent = sigmetReports.length;
        byId('security-count').textContent = securityReports.length;
        byId('grid-count').textContent = grids.reduce((total, item) => total + item.count, 0);
        byId('station-count').textContent = stations.length;
        byId('segment-count').textContent = segments.length;
        byId('diagnostic-count').textContent = diagnostics.length;
        byId('uplinks').textContent = decoder.stats.uplinks.toLocaleString();
        byId('frames').textContent = decoder.stats.frames.toLocaleString();
        byId('products').textContent = Object.values(decoder.stats.products).reduce((sum, count) => sum + count, 0).toLocaleString();
        byId('errors').textContent = decoder.stats.errors.toLocaleString();
        byId('last-received').textContent = time(receivedMs);
        byId('state-note').textContent = `Updated ${time(Date.now())}; all retained, unexpired products shown; decoded event stream capped at ${MAX_EVENTS}`;
        renderStationComparison(stations);
        renderCoverageMap(stations);
        renderWatchlist();
        sortState();
        filterState();
    }
    function scheduleState() { if (!pendingState) pendingState = setTimeout(renderState, Math.max(250, 5000 - (Date.now() - lastStateRenderMs))); }

    function stationIdentity(header) {
        if (!header || (!header.lat && !header.lon)) return { key: 'unknown', label: 'Unknown ground station' };
        const key = `${header.lat.toFixed(4)},${header.lon.toFixed(4)}`;
        const label = stationLabel(header);
        const range = distanceAndBearing(receiverPosition, [header.lat, header.lon]);
        return { key, label: range ? `${label} · ${range}` : label };
    }

    function addRssi(timestamp, value, header) {
        if (!Number.isFinite(value)) return;
        const identity = stationIdentity(header);
        let series = rssiSeries.get(identity.key);
        if (!series) {
            series = { key: identity.key, label: identity.label, points: [] };
            rssiSeries.set(identity.key, series);
        } else {
            series.label = identity.label;
        }
        series.points.push({ time: timestamp, value });
        if (series.points.length > MAX_RSSI_POINTS_PER_STATION) series.points.splice(0, series.points.length - MAX_RSSI_POINTS_PER_STATION);
        const cutoff = timestamp - RSSI_RETENTION_MS;
        while (series.points.length && series.points[0].time < cutoff) series.points.shift();
        if (!rssiPaused && !chartFrame) chartFrame = requestAnimationFrame(drawRssiChart);
    }

    function drawRssiChart() {
        chartFrame = null;
        const container = byId('rssi-charts');
        const cutoff = Date.now() - RSSI_RETENTION_MS;
        for (const [key, series] of rssiSeries) {
            while (series.points.length && series.points[0].time < cutoff) series.points.shift();
            if (!series.points.length) rssiSeries.delete(key);
        }
        if (!rssiSeries.size) {
            container.innerHTML = '<div class="rssi-empty">Waiting for RSSI data…</div>';
            return;
        }
        const keys = [...rssiSeries.keys()];
        for (const element of [...container.children]) {
            if (!keys.includes(element.dataset.station)) element.remove();
        }
        const visibleSeries = [...rssiSeries.values()].map((series) => ({ ...series, points: series.points.filter((point) => point.time >= Date.now() - rssiWindowMs) })).filter((series) => series.points.length);
        const sharedValues = byId('rssi-shared-scale').checked ? visibleSeries.flatMap((series) => series.points.map((point) => point.value)) : null;
        for (const series of visibleSeries) drawRssiSeries(container, series, sharedValues);
    }

    function drawRssiSeries(container, series, sharedValues) {
        let card = [...container.children].find((element) => element.dataset.station === series.key);
        if (!card) {
            card = document.createElement('article');
            card.className = 'rssi-chart-card';
            card.dataset.station = series.key;
            card.innerHTML = '<div class="rssi-chart-title"><div><h3></h3><small></small></div><div class="rssi-stats"><span>Rate <strong data-stat="rate">—</strong></span><span>Outages <strong data-stat="outages">—</strong></span><span>Current <strong data-stat="current">—</strong></span><span>Average <strong data-stat="average">—</strong></span><span>Median <strong data-stat="median">—</strong></span><span>P10–P90 <strong data-stat="percentiles">—</strong></span><span>σ <strong data-stat="deviation">—</strong></span><span>Min–Max <strong data-stat="range">—</strong></span></div></div><div class="chart-label">RSSI · dBFS</div><div class="chart-wrap"><canvas class="rssi-chart" role="img"></canvas></div><div class="chart-label">Packet rate · packets/second</div><div class="rate-wrap"><canvas class="rate-chart" role="img"></canvas></div><div class="histogram-panel"><div class="chart-label">RSSI distribution</div><div class="histogram-wrap"><canvas class="histogram-chart" role="img"></canvas></div></div>';
            container.appendChild(card);
        }
        const rssiPoints = series.points;
        card.querySelector('h3').textContent = series.label;
        card.querySelector('small').textContent = `${rssiPoints.length.toLocaleString()} packets in window`;
        const canvas = card.querySelector('canvas');
        canvas.setAttribute('aria-label', `UAT uplink RSSI over time for ${series.label}`);
        const rect = canvas.getBoundingClientRect();
        const ratio = Math.min(window.devicePixelRatio || 1, 1.25);
        canvas.width = Math.max(1, Math.round(rect.width * ratio));
        canvas.height = Math.max(1, Math.round(rect.height * ratio));
        const context = canvas.getContext('2d');
        context.scale(ratio, ratio);
        context.clearRect(0, 0, rect.width, rect.height);
        const values = rssiPoints.map((point) => point.value);
        const current = values[values.length - 1];
        const average = values.reduce((sum, value) => sum + value, 0) / values.length;
        const minimum = Math.min(...values);
        const maximum = Math.max(...values);
        const sorted = [...values].sort((a, b) => a - b);
        const quantile = (fraction) => sorted[Math.min(sorted.length - 1, Math.floor((sorted.length - 1) * fraction))];
        const median = quantile(.5), p10 = quantile(.1), p90 = quantile(.9);
        const deviation = Math.sqrt(values.reduce((sum, value) => sum + (value - average) ** 2, 0) / values.length);
        card.querySelector('[data-stat="current"]').textContent = `${current.toFixed(1)} dBFS`;
        card.querySelector('[data-stat="average"]').textContent = `${average.toFixed(1)} dBFS`;
        card.querySelector('[data-stat="median"]').textContent = `${median.toFixed(1)} dBFS`;
        card.querySelector('[data-stat="percentiles"]').textContent = `${p10.toFixed(1)}–${p90.toFixed(1)}`;
        card.querySelector('[data-stat="deviation"]').textContent = `${deviation.toFixed(2)} dB`;
        card.querySelector('[data-stat="range"]').textContent = `${minimum.toFixed(1)}–${maximum.toFixed(1)}`;

        const pad = { left: 52, right: 14, top: 12, bottom: 28 };
        const width = rect.width - pad.left - pad.right;
        const height = rect.height - pad.top - pad.bottom;
        const end = Math.max(Date.now(), rssiPoints[rssiPoints.length - 1].time);
        const start = end - rssiWindowMs;
        const outages = outageRanges(rssiPoints, start, end);
        const outageSeconds = outages.reduce((total, outage) => total + outage.stop - outage.start, 0) / 1000;
        card.querySelector('[data-stat="outages"]').textContent = `${outages.length} · ${outageSeconds.toFixed(0)}s`;
        const recentPackets = rssiPoints.filter((point) => point.time >= end - 60000).length;
        card.querySelector('[data-stat="rate"]').textContent = `${(recentPackets / 60).toFixed(2)} pkt/s`;
        const scaleValues = sharedValues || values;
        const floor = Math.floor((Math.min(...scaleValues) - 5) / 10) * 10;
        const ceiling = Math.ceil((Math.max(...scaleValues) + 5) / 10) * 10;
        const low = Math.min(-40, floor);
        const high = Math.max(-20, ceiling);
        const x = (timestamp) => pad.left + Math.max(0, Math.min(1, (timestamp - start) / rssiWindowMs)) * width;
        const y = (value) => pad.top + (high - value) / (high - low) * height;

        context.fillStyle = '#ff667826';
        outages.forEach((outage) => context.fillRect(x(outage.start), pad.top, Math.max(1, x(outage.stop) - x(outage.start)), height));

        context.font = '11px system-ui,sans-serif';
        context.fillStyle = '#9fb0cf';
        context.strokeStyle = '#23375f';
        context.lineWidth = 1;
        for (let value = Math.ceil(low / 10) * 10; value <= high; value += 10) {
            const at = y(value);
            context.beginPath(); context.moveTo(pad.left, at); context.lineTo(rect.width - pad.right, at); context.stroke();
            context.fillText(`${value}`, 10, at + 4);
        }
        const windowMinutes = rssiWindowMs / 60000;
        const tickMinutes = windowMinutes <= 15 ? 5 : windowMinutes <= 30 ? 10 : 15;
        for (let minutes = 0; minutes <= windowMinutes; minutes += tickMinutes) {
            const at = pad.left + minutes / windowMinutes * width;
            context.beginPath(); context.moveTo(at, pad.top); context.lineTo(at, pad.top + height); context.stroke();
            context.fillText(minutes === windowMinutes ? 'now' : `−${windowMinutes - minutes}m`, at - (minutes === windowMinutes ? 22 : 10), rect.height - 8);
        }
        const gradient = context.createLinearGradient(0, pad.top, 0, pad.top + height);
        gradient.addColorStop(0, '#49d17d'); gradient.addColorStop(.55, '#53c7ff'); gradient.addColorStop(1, '#ff6678');
        context.strokeStyle = gradient;
        context.lineWidth = 2;
        context.beginPath();
        rssiPoints.forEach((point, index) => { const px = x(point.time), py = y(point.value); if (index) context.lineTo(px, py); else context.moveTo(px, py); });
        context.stroke();
        context.fillStyle = '#fff'; context.beginPath(); context.arc(x(rssiPoints[rssiPoints.length - 1].time), y(current), 3, 0, Math.PI * 2); context.fill();
        drawPacketRate(card, rssiPoints, start, end, outages);
        card.querySelector('.histogram-panel').hidden = !byId('rssi-histogram').checked;
        if (byId('rssi-histogram').checked) drawHistogram(card, values, minimum, maximum);
        else { const histogram = card.querySelector('.histogram-chart'); histogram.width = 1; histogram.height = 1; }
    }

    function outageRanges(points, start, end) {
        const ranges = [], visible = points.filter((point) => point.time >= start && point.time <= end).sort((a, b) => a.time - b.time);
        let previous = start;
        for (const point of visible) { if (point.time - previous > OUTAGE_GAP_MS) ranges.push({ start: previous, stop: point.time }); previous = point.time; }
        if (end - previous > OUTAGE_GAP_MS) ranges.push({ start: previous, stop: end });
        return ranges;
    }

    function drawPacketRate(card, points, start, end, outages) {
        const canvas = card.querySelector('.rate-chart');
        canvas.setAttribute('aria-label', `UAT packet rate over time for ${card.querySelector('h3').textContent}`);
        const rect = canvas.getBoundingClientRect(), ratio = Math.min(window.devicePixelRatio || 1, 1.25);
        canvas.width = Math.max(1, Math.round(rect.width * ratio)); canvas.height = Math.max(1, Math.round(rect.height * ratio));
        const context = canvas.getContext('2d'); context.scale(ratio, ratio); context.clearRect(0, 0, rect.width, rect.height);
        const bucketMs = rssiWindowMs <= 15 * 60000 ? 10000 : rssiWindowMs <= 30 * 60000 ? 30000 : 60000;
        const buckets = new Array(Math.ceil((end - start) / bucketMs)).fill(0);
        for (const point of points) { const index = Math.floor((point.time - start) / bucketMs); if (index >= 0 && index < buckets.length) buckets[index]++; }
        const rates = buckets.map((count) => count / (bucketMs / 1000)), maximum = Math.max(1, ...rates);
        const pad = { left: 52, right: 14, top: 8, bottom: 22 }, width = rect.width - pad.left - pad.right, height = rect.height - pad.top - pad.bottom;
        const xTime = (timestamp) => pad.left + (timestamp - start) / (end - start) * width;
        context.fillStyle = '#ff667826'; outages.forEach((outage) => context.fillRect(xTime(outage.start), pad.top, Math.max(1, xTime(outage.stop) - xTime(outage.start)), height));
        context.font = '10px system-ui,sans-serif'; context.fillStyle = '#9fb0cf'; context.strokeStyle = '#23375f'; context.lineWidth = 1;
        for (let step = 0; step <= 2; step++) { const value = maximum * step / 2, y = pad.top + height - step / 2 * height; context.beginPath(); context.moveTo(pad.left, y); context.lineTo(rect.width - pad.right, y); context.stroke(); context.fillText(value.toFixed(1), 8, y + 3); }
        context.fillStyle = '#53c7ff';
        rates.forEach((rate, index) => { const x = pad.left + index / rates.length * width, barWidth = Math.max(1, width / rates.length - 1), barHeight = rate / maximum * height; context.fillRect(x, pad.top + height - barHeight, barWidth, barHeight); });
        context.fillStyle = '#9fb0cf'; context.fillText(`bucket ${bucketMs / 1000}s`, rect.width - 72, rect.height - 6);
    }

    function drawHistogram(card, values, minimum, maximum) {
        const canvas = card.querySelector('.histogram-chart'), rect = canvas.getBoundingClientRect(), ratio = Math.min(window.devicePixelRatio || 1, 1.25);
        canvas.width = Math.max(1, Math.round(rect.width * ratio)); canvas.height = Math.max(1, Math.round(rect.height * ratio));
        const context = canvas.getContext('2d'); context.scale(ratio, ratio); context.clearRect(0, 0, rect.width, rect.height);
        const binWidth = 1, low = Math.floor(minimum), high = Math.ceil(maximum), bins = new Array(Math.max(1, high - low + 1)).fill(0);
        values.forEach((value) => bins[Math.max(0, Math.min(bins.length - 1, Math.floor((value - low) / binWidth)))]++);
        const peak = Math.max(...bins), pad = { left: 42, right: 12, top: 8, bottom: 20 }, width = rect.width - pad.left - pad.right, height = rect.height - pad.top - pad.bottom;
        context.fillStyle = '#49d17d'; bins.forEach((count, index) => { const bar = count / peak * height, x = pad.left + index / bins.length * width; context.fillRect(x, pad.top + height - bar, Math.max(1, width / bins.length - 1), bar); });
        context.fillStyle = '#9fb0cf'; context.font = '10px system-ui,sans-serif'; context.fillText(`${low} dBFS`, pad.left, rect.height - 5); context.fillText(`${high} dBFS`, rect.width - pad.right - 48, rect.height - 5);
    }

    decoder.on((kind, item) => {
        if (kind !== 'station' && kind !== 'grid') addEvent(kind, item, (item && (item.rxMs || item.timeMs)) || receivedMs);
        evaluateProductAlert(kind, item);
        scheduleState();
    });
    const events = new EventSource('/fisb/events');
    events.onopen = () => { streamOpens++; if (streamOpens > 1) streamReconnects++; connectionLostMs = 0; reconnectAttempts = 0; renderConnectionBanner(); byId('connection').textContent = '● Connected'; byId('connection').className = 'open'; };
    events.onerror = () => { if (!connectionLostMs) connectionLostMs = Date.now(); reconnectAttempts++; renderConnectionBanner(); byId('connection').textContent = '↻ Reconnecting'; byId('connection').className = 'error'; };
    events.addEventListener('replay-complete', () => {
        replaying = false;
        replayDurationMs = Date.now() - replayStartedMs;
        lastRepeatedCount = decoder.stats.dispositions.repeated;
        byId('phase').textContent = 'Live';
        decoder.expire(Date.now());
        scheduleState();
    });
    events.onmessage = (event) => {
        let message;
        streamBytes += event.data.length;
        try { message = JSON.parse(event.data); } catch (_) { return; }
        if (!message.hex || message.hex.length !== 1104) return;
        receivedMs = message.received_ms || Date.now();
        const payload = F.deinterleave(message.hex);
        const packetHeader = F.decode.uplinkHeader(payload);
        activeStationLabel = stationIdentity(packetHeader).label;
        const header = decoder.ingestUplink(payload, { timestampMs: receivedMs, rssiDbm: message.rssi_dbfs });
        activeStationLabel = '';
        addRssi(receivedMs, Number(message.rssi_dbfs), header);
        if (decoder.stats.uplinks % 500 === 0) enforceMemoryLimits();
        scheduleState();
    };

    typeFilter.value = preferences.eventType || 'all';
    search.value = preferences.search || '';
    byId('state-sort').value = preferences.stateSort || 'newest';
    byId('rssi-window').value = String(preferences.rssiWindowMinutes || 15);
    byId('rssi-shared-scale').checked = !!preferences.rssiSharedScale;
    byId('rssi-histogram').checked = !!preferences.rssiHistogram;
    byId('alert-flight-category').checked = !!preferences.alertRules.flightCategory;
    byId('alert-runway').checked = !!preferences.alertRules.runway;
    byId('alert-sigmet-radius').value = preferences.alertRules.sigmetRadiusNm;
    byId('alert-station-seconds').value = preferences.alertRules.stationSeconds;
    byId('alert-rssi').value = preferences.alertRules.rssiDbfs;
    byId('alert-sound').checked = !!preferences.alertSound;
    byId('display-density').value = preferences.density || 'comfortable';
    byId('display-contrast').checked = !!preferences.highContrast;
    byId('display-colorblind').checked = !!preferences.colorSafe;
    byId('display-motion').checked = !!preferences.reduceMotion;
    if (preferences.mobileFocus == null) preferences.mobileFocus = matchMedia('(max-width: 700px)').matches;
    byId('display-mobile').checked = !!preferences.mobileFocus;
    applyDisplayPreferences();
    rssiWindowMs = Number(byId('rssi-window').value) * 60000;
    typeFilter.addEventListener('change', () => { preferences.eventType = typeFilter.value; savePreferences(); filterAll(); });
    search.addEventListener('input', () => { preferences.search = search.value; savePreferences(); filterAll(); filterState(); });
    byId('state-sort').addEventListener('change', () => { preferences.stateSort = byId('state-sort').value; savePreferences(); sortState(); });
    pauseButton.addEventListener('click', () => { if (paused) resumeEvents(false); else { paused = true; updatePauseControls(); } });
    byId('jump-live').addEventListener('click', () => resumeEvents(true));
    byId('clear').addEventListener('click', () => log.replaceChildren());
    byId('rssi-window').addEventListener('change', (event) => { rssiWindowMs = Number(event.target.value) * 60000; preferences.rssiWindowMinutes = Number(event.target.value); savePreferences(); drawRssiChart(); });
    byId('rssi-shared-scale').addEventListener('change', () => { preferences.rssiSharedScale = byId('rssi-shared-scale').checked; savePreferences(); drawRssiChart(); });
    byId('rssi-histogram').addEventListener('change', () => { preferences.rssiHistogram = byId('rssi-histogram').checked; savePreferences(); drawRssiChart(); });
    byId('rssi-pause').addEventListener('click', (event) => { rssiPaused = !rssiPaused; event.target.textContent = rssiPaused ? 'Resume graph' : 'Pause graph'; if (!rssiPaused) drawRssiChart(); });
    document.querySelectorAll('#station-table th').forEach((heading) => heading.addEventListener('click', () => { const key = heading.dataset.sort; stationTableSort = { key, direction: stationTableSort.key === key ? -stationTableSort.direction : key === 'station' || key === 'health' ? 1 : -1 }; scheduleState(); }));
    document.querySelectorAll('[data-export]').forEach((button) => button.addEventListener('click', () => exportData(button.dataset.export)));
    byId('copy-view-link').addEventListener('click', () => copyViewLink().catch(() => {}));
    const updateAlertRuleSummary = () => {
        const enabled = [byId('alert-flight-category').checked, byId('alert-runway').checked, Number(byId('alert-sigmet-radius').value) > 0, Number(byId('alert-station-seconds').value) > 0, Number(byId('alert-rssi').value) < 0].filter(Boolean).length;
        byId('alert-rule-summary').textContent = `${enabled} rules enabled · audible ${byId('alert-sound').checked ? 'on' : 'off'}`;
    };
    const saveAlertRules = () => {
        preferences.alertRules = { flightCategory: byId('alert-flight-category').checked, runway: byId('alert-runway').checked, sigmetRadiusNm: Number(byId('alert-sigmet-radius').value), stationSeconds: Number(byId('alert-station-seconds').value), rssiDbfs: Number(byId('alert-rssi').value) };
        savePreferences(); updateAlertRuleSummary();
    };
    document.querySelectorAll('.alert-rules input').forEach((input) => input.addEventListener('change', saveAlertRules));
    byId('alert-sound').addEventListener('change', () => { preferences.alertSound = byId('alert-sound').checked; savePreferences(); updateAlertRuleSummary(); const AudioContextClass = window.AudioContext || window.webkitAudioContext; if (preferences.alertSound && AudioContextClass) { alertAudioContext ||= new AudioContextClass(); alertAudioContext.resume(); } });
    updateAlertRuleSummary();
    const muteButton = byId('alert-mute');
    const updateMuteButton = () => {
        const remaining = Math.max(0, (preferences.alertMutedUntil || 0) - Date.now());
        muteButton.textContent = remaining ? `Muted ${Math.ceil(remaining / 60000)} min` : 'Mute 15 min';
        muteButton.classList.toggle('active', !!remaining);
    };
    muteButton.addEventListener('click', () => {
        preferences.alertMutedUntil = (preferences.alertMutedUntil || 0) > Date.now() ? 0 : Date.now() + 15 * 60000;
        savePreferences(); updateMuteButton();
    });
    updateMuteButton();
    setInterval(updateMuteButton, 10000);
    const saveDisplayPreferences = () => { preferences.density = byId('display-density').value; preferences.highContrast = byId('display-contrast').checked; preferences.colorSafe = byId('display-colorblind').checked; preferences.reduceMotion = byId('display-motion').checked; preferences.mobileFocus = byId('display-mobile').checked; savePreferences(); applyDisplayPreferences(); scheduleState(); };
    byId('display-density').addEventListener('change', saveDisplayPreferences);
    byId('display-contrast').addEventListener('change', saveDisplayPreferences);
    byId('display-colorblind').addEventListener('change', saveDisplayPreferences);
    byId('display-motion').addEventListener('change', saveDisplayPreferences);
    byId('display-mobile').addEventListener('change', saveDisplayPreferences);
    const notificationButton = byId('notification-toggle');
    const updateNotificationButton = () => {
        if (!('Notification' in window)) { notificationButton.textContent = 'Notifications unavailable'; notificationButton.disabled = true; return; }
        notificationButton.textContent = Notification.permission === 'granted' && preferences.notifications ? 'Browser notifications enabled' : Notification.permission === 'denied' ? 'Notifications blocked by browser' : 'Enable browser notifications';
    };
    notificationButton.addEventListener('click', async () => { if (!('Notification' in window)) return; const permission = await Notification.requestPermission(); preferences.notifications = permission === 'granted'; savePreferences(); updateNotificationButton(); });
    updateNotificationButton();
    byId('detail-close').addEventListener('click', () => { byId('detail-dialog').close(); currentDetail = null; const url = new URL(location.href); url.searchParams.delete('detail'); history.replaceState(null, '', url); });
    document.querySelectorAll('[data-detail-view]').forEach((button) => button.addEventListener('click', () => renderDetail(button.dataset.detailView)));
    byId('detail-dialog').addEventListener('click', (event) => { if (event.target === byId('detail-dialog')) byId('detail-dialog').close(); });
    window.addEventListener('resize', () => { if (!chartFrame) chartFrame = requestAnimationFrame(drawRssiChart); scheduleState(); });
    setInterval(() => { decoder.expire(Date.now()); scheduleState(); }, 30000);
    // One 1 s tick instead of four timers. Display-only work pauses while the tab is hidden;
    // station alerts keep running so notifications still fire in the background.
    const everySecond = () => {
        evaluateStationAlerts();
        if (document.hidden) return;
        renderEventRates();
        renderSessionMetrics();
        renderConnectionBanner();
    };
    setInterval(everySecond, 1000);
    document.addEventListener('visibilitychange', () => { if (!document.hidden) { everySecond(); scheduleState(); } });
    setInterval(enforceMemoryLimits, 15000);
    fetch('data/receiver.json').then((response) => response.ok ? response.json() : null).then((receiver) => {
        if (receiver && Number.isFinite(receiver.lat) && Number.isFinite(receiver.lon)) {
            receiverPosition = [receiver.lat, receiver.lon];
            scheduleState();
        }
    }).catch(() => {});
    installSectionFilters();
    installCollapsibles();
    ['texts', 'sua-reports', 'reports', 'segments', 'diagnostics-list'].forEach((id) => byId(id)?.closest('article')?.classList.add('mobile-secondary'));
    ['gridded-products', 'rssi-history', 'coverage-overview', 'session-diagnostics', 'event-stream'].forEach((id) => byId(id)?.classList.add('mobile-secondary'));
    renderEventRates();
    renderSessionMetrics();
    renderAlerts();
    renderState();
})();
