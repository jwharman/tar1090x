/* FIS-B layers for tar1090/OpenLayers. Requires fisb.js and fisb_stations.js. */
(function (root) {
    'use strict';

    const ol = root.ol;
    const F = root.Fisb;
    if (!ol || !F) throw new Error('tar1090-fisb requires OpenLayers and fisb.js');

    const METAR_COLORS = { VFR: '#24a148', MVFR: '#1976d2', IFR: '#e53935', LIFR: '#b42fb4' };
    const PRODUCT_COLORS = { notam: '#d22', tfr: '#f00', sigmet: '#e60', airmet: '#d90', cwa: '#a4c', sua: '#777' };
    const SYMBOLS = { metar: '●', taf: 'T', pirep: '◆', notam: 'N', tfr: 'T', sigmet: 'S', airmet: 'A', cwa: 'C', sua: 'U', winds: 'W', stations: '▲' };
    const LAYER_HELP = {
        metar: 'Current observed airport weather. Marker color is VFR (green), MVFR (blue), IFR (red), or LIFR (magenta). Hover for received METAR and TAF text.',
        taf: 'Terminal Aerodrome Forecast: expected conditions near an airport, commonly covering 24–30 hours. Hover for received TAF and METAR text.',
        pirep: 'Pilot report of encountered conditions. Amber ◆ markers are routine UA reports; larger red ◆! markers are urgent UUA reports.',
        notam: 'Notice to Air Missions affecting airports, facilities, procedures, or airspace. FIS-B NOTAM coverage is incomplete; verify officially.',
        tfr: 'Temporary Flight Restriction boundary. For situational awareness only; verify current dimensions and validity with FAA/FSS/ATC.',
        sigmet: 'Significant hazardous weather warning, potentially including severe turbulence, severe icing, convection, dust, or volcanic ash.',
        airmet: 'AIRMET or G-AIRMET advisory for moderate icing/turbulence, IFR, mountain obscuration, strong winds, or freezing levels.',
        cwa: 'Center Weather Advisory: short-duration regional warning for developing or immediate hazards, generally valid for up to two hours.',
        sua: 'Special-use airspace status or boundary. Activity status and times must be independently verified.',
        winds: 'Forecast wind direction, speed, and temperature at specified altitudes above mean sea level.',
        radarConus: 'CONUS NEXRAD precipitation mosaic covering the continental United States. Broader coverage generally updates less often than regional radar. Not tactical radar.',
        radarRegional: 'Regional NEXRAD precipitation mosaic for the receiver area. Green is lighter; warmer colors are progressively stronger returns. Not tactical radar.',
        lightning: 'Detected lightning strike-count classes. Warmer colors indicate more strikes in the grid cell.',
        cloudTops: 'Estimated cloud-top altitude. Colors progress from lower/cooler colors to warmer colors for higher tops.',
        icing: 'Forecast icing severity at the selected altitude: trace, light, moderate, severe, or heavy. Large-droplet indications require extra caution.',
        turbulence: 'Forecast turbulence at the selected altitude using eddy dissipation rate ×100. Green/yellow is lower; orange/red/dark red is stronger.',
        stations: 'UAT ground station broadcasting the received FIS-B products. Reception and available products depend on line of sight and broadcast cycle.',
    };
    const PRODUCT_GUIDANCE = {
        11: 'AIRMET: widespread moderate icing, turbulence, strong winds, IFR, or mountain-obscuration conditions.',
        12: 'SIGMET: significant hazardous weather such as severe icing or turbulence, convection, dust, or volcanic ash.',
        14: 'G-AIRMET: graphical forecast of moderate or widespread aviation hazards over the shown area.',
    };
    const GAIRMET_HAZARDS = {
        TURB: ['Tango', 'Moderate turbulence'],
        LLWS: ['Tango', 'Low-level wind shear below 2,000 ft AGL'],
        SFC: ['Tango', 'Sustained surface winds of 30 kt or greater'],
        ICING: ['Zulu', 'Moderate icing'],
        FRZLVL: ['Zulu', 'Freezing-level information'],
        IFR: ['Sierra', 'Widespread ceilings below 1,000 ft and/or visibility below 3 statute miles'],
        MTN: ['Sierra', 'Mountain obscuration'],
        TFR: ['G-AIRMET', 'Graphical aviation hazard area'],
    };
    const GAIRMET_CONDITIONS = {
        PCPN: 'precipitation', BR: 'mist', FG: 'fog', HZ: 'haze', FU: 'smoke',
        BLSN: 'blowing snow', CLDS: 'clouds', DU: 'dust', ASH: 'volcanic ash',
    };
    const STALE_AFTER_MS = 20 * 60 * 1000;

    const escapeHtml = (value) => String(value == null ? '' : value)
        .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    const project = (latLon) => ol.proj.fromLonLat([latLon[1], latLon[0]]);

    function pointStyle(symbol, color, fontSize) {
        return new ol.style.Style({
            text: new ol.style.Text({
                text: symbol, font: `bold ${fontSize || 14}px sans-serif`, fill: new ol.style.Fill({ color }),
                stroke: new ol.style.Stroke({ color: '#fff', width: 2 }),
            }),
        });
    }

    function shapeStyle(color, fill) {
        return new ol.style.Style({
            stroke: new ol.style.Stroke({ color, width: 2 }),
            fill: new ol.style.Fill({ color: fill || color + '28' }),
        });
    }

    function colorWithOpacity(color, opacity) {
        const hex = String(color || '').replace(/^#/, '');
        const expanded = hex.length === 3 ? hex.split('').map((part) => part + part).join('') : hex;
        if (!/^[0-9a-f]{6}$/i.test(expanded)) return color;
        const value = parseInt(expanded, 16);
        return `rgba(${value >> 16},${(value >> 8) & 255},${value & 255},${opacity})`;
    }

    function layer(title, style) {
        const source = new ol.source.Vector({ wrapX: false });
        const result = new ol.layer.Vector({ source, visible: false, style });
        const name = 'fisb_' + title.replace(/^FIS-B · /, '').toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_|_$/g, '');
        result.set('name', name);
        result.set('title', title);
        result.set('baseTitle', title);
        result.set('type', 'overlay');
        result.set('fisb', true);
        result.setZIndex(120);
        result.setVisible(localStorage.getItem('layer_' + name) === 'true');
        result.on('change:visible', () => localStorage.setItem('layer_' + name, result.getVisible()));
        return result;
    }

    function feature(geometry, properties) {
        return new ol.Feature(Object.assign({ geometry, fisb: true }, properties));
    }

    function ageLabel(ageMs) {
        if (!Number.isFinite(ageMs) || ageMs < 0) return 'age unknown';
        if (ageMs < 60000) return `${Math.max(0, Math.floor(ageMs / 1000))}s old`;
        if (ageMs < 3600000) return `${Math.floor(ageMs / 60000)}m old`;
        return `${Math.floor(ageMs / 3600000)}h old`;
    }

    function distanceNm(a, b) {
        if (!a || !b) return Infinity;
        const rad = Math.PI / 180, dLat = (b[0] - a[0]) * rad, dLon = (b[1] - a[1]) * rad;
        const value = Math.sin(dLat / 2) ** 2 + Math.cos(a[0] * rad) * Math.cos(b[0] * rad) * Math.sin(dLon / 2) ** 2;
        return 3440.065 * 2 * Math.atan2(Math.sqrt(value), Math.sqrt(1 - value));
    }

    function circleGeometry(center, radiusNm) {
        const points = [];
        const lat = center[0] * Math.PI / 180;
        const angular = radiusNm / 3440.065;
        for (let i = 0; i <= 64; i++) {
            const bearing = i * 2 * Math.PI / 64;
            const outLat = Math.asin(Math.sin(lat) * Math.cos(angular) + Math.cos(lat) * Math.sin(angular) * Math.cos(bearing));
            const outLon = center[1] * Math.PI / 180 + Math.atan2(Math.sin(bearing) * Math.sin(angular) * Math.cos(lat), Math.cos(angular) - Math.sin(lat) * Math.sin(outLat));
            points.push(ol.proj.fromLonLat([outLon * 180 / Math.PI, outLat * 180 / Math.PI]));
        }
        return new ol.geom.LineString(points);
    }

    function outlineGeometry(outline) {
        if (outline.shape === 'circle' && outline.center) return circleGeometry(outline.center, outline.radiusNm || 0);
        if (!outline.points || !outline.points.length) return null;
        const points = outline.points.map(project);
        if (outline.shape === 'line') return new ol.geom.LineString(points);
        if (points.length > 2) {
            points.push(points[0].slice());
        }
        return new ol.geom.LineString(points);
    }

    function reportHtml(report, outline) {
        const alt = outline && outline.hi ? `\n${outline.lo || 0}–${outline.hi} ft${outline.agl ? ' AGL' : ''}` : '';
        const gairmet = report.productId === 14 && outline ? gairmetDetails(report, outline) : '';
        return `<b>${escapeHtml(report.product || F.PRODUCT_NAMES[report.productId] || 'FIS-B')}</b>` +
            (report.location ? ` · ${escapeHtml(report.location)}` : '') +
            (PRODUCT_GUIDANCE[report.productId] ? `<div><b>What it conveys:</b> ${escapeHtml(PRODUCT_GUIDANCE[report.productId])}</div>` : '') +
            gairmet + `<pre>${escapeHtml((report.text || '').trim() + (gairmet ? '' : alt))}</pre>`;
    }

    function formatUtc(timeMs) {
        if (!timeMs) return 'open-ended';
        return new Date(timeMs).toISOString().slice(5, 16).replace('T', ' ') + 'Z';
    }

    function formatAltitude(outline) {
        const lo = Number.isFinite(outline.lo) ? outline.lo : 0;
        const hi = Number.isFinite(outline.hi) && outline.hi > 0 ? outline.hi : 0;
        const datum = outline.agl ? ' AGL' : ' MSL';
        if (!hi) return lo ? `${lo.toLocaleString()} ft${datum} and above` : `Surface${datum}`;
        if (!lo) return `Surface–${hi.toLocaleString()} ft${datum}`;
        return `${lo.toLocaleString()}–${hi.toLocaleString()} ft${datum}`;
    }

    function gairmetDetails(report, outline) {
        const hazard = GAIRMET_HAZARDS[outline.element] || ['G-AIRMET', outline.element || 'Graphical hazard'];
        const conditions = (outline.conditions || []).map((item) => GAIRMET_CONDITIONS[item] || item.toLowerCase());
        const now = Date.now();
        const periods = (outline.times || []).map(([start, stop]) => {
            const state = start && now < start ? 'upcoming' : stop && now >= stop ? 'ended' : 'active';
            return `${formatUtc(start)}–${formatUtc(stop)} (${state})`;
        });
        const shape = outline.shape === 'polygon' ? `Outlined area (${(outline.points || []).length} vertices)`
            : outline.shape === 'circle' ? `Circle, ${outline.radiusNm || 0} NM radius`
                : outline.shape === 'line' ? 'Forecast contour line' : outline.shape;
        return `<div style="margin-top:4px"><b>Hazard:</b> ${escapeHtml(hazard[0])} — ${escapeHtml(hazard[1])}</div>` +
            (conditions.length ? `<div><b>Conditions:</b> ${escapeHtml(conditions.join(', '))}</div>` : '') +
            `<div><b>Vertical extent:</b> ${escapeHtml(formatAltitude(outline))}</div>` +
            (periods.length ? `<div><b>Valid:</b> ${periods.map(escapeHtml).join('<br>')}</div>` : '') +
            `<div><b>Area:</b> ${escapeHtml(shape || 'Graphical area')}</div>` +
            (report.rxMs ? `<div><b>Received:</b> ${escapeHtml(formatUtc(report.rxMs))}</div>` : '');
    }

    function reportFeatures(decoder, predicate, color, requireText) {
        const output = [];
        for (const report of decoder.reports.values()) {
            if (!predicate(report)) continue;
            // NOTAM and TFR TWGO metadata/graphics can arrive before their
            // separately transmitted text. Do not show a title-only marker
            // while the report is still incomplete.
            if (requireText && !String(report.text || '').trim()) continue;
            const outlines = [...F.reportOutlines(report).values()];
            for (const outline of outlines) {
                const geometry = outlineGeometry(outline);
                if (geometry) output.push(feature(geometry, { color, html: reportHtml(report, outline), label: report.product, fisbKey: report.key, receivedMs: report.rxMs || 0 }));
            }
            if (!outlines.length) {
                const position = report.location && F.stationPosition(report.location, decoder);
                if (position) output.push(feature(new ol.geom.Point(project(position)), { color, html: reportHtml(report), label: report.product, fisbKey: report.key, receivedMs: report.rxMs || 0 }));
            }
        }
        return output;
    }

    function textFeatures(decoder, kind, symbol, color) {
        const output = [];
        for (const item of decoder.texts.values()) {
            if (item.kind !== kind) continue;
            let position = F.stationPosition(item.id, decoder);
            const pirep = kind === 'PIREP' ? F.parsePirep(item.text) : null;
            if (pirep) position = F.pirepPosition(pirep, decoder);
            if (!position) continue;
            const itemColor = kind === 'METAR' ? (METAR_COLORS[item.category] || '#888') : color;
            let html = `<b>${escapeHtml(kind)} ${escapeHtml(item.id)}</b><pre>${escapeHtml(item.text)}</pre>`;
            if (pirep) {
                const details = F.pirepDetails(pirep);
                html = `<b style="color:${pirep.urgent ? '#d7191c' : '#9a5a00'}">${pirep.urgent ? 'URGENT PIREP (UUA)' : 'Routine PIREP (UA)'}</b>` +
                    `<div>${details.map(([label, value]) => `<b>${escapeHtml(label)}:</b> ${escapeHtml(value)}`).join('<br>')}</div><pre>${escapeHtml(item.text)}</pre>`;
            }
            if (kind === 'METAR' || kind === 'TAF') {
                const weather = [...decoder.texts.values()]
                    .filter((candidate) => candidate.id === item.id && (candidate.kind === 'METAR' || candidate.kind === 'TAF'))
                    .sort((a, b) => (a.kind === 'METAR' ? -1 : 1) - (b.kind === 'METAR' ? -1 : 1));
                html = weather.map((candidate) =>
                    `<b>${escapeHtml(candidate.kind)} ${escapeHtml(candidate.id)}</b><pre>${escapeHtml(candidate.text)}</pre>`
                ).join('');
            }
            output.push(feature(new ol.geom.Point(project(position)), {
                color: pirep && pirep.urgent ? '#d7191c' : pirep ? '#e88b00' : itemColor,
                symbol: pirep && pirep.urgent ? '◆!' : symbol,
                fontSize: pirep && pirep.urgent ? 17 : 14,
                urgent: !!(pirep && pirep.urgent), label: item.id,
                html, fisbKey: item.key, receivedMs: item.rxMs || item.timeMs || 0,
            }));
        }
        return output;
    }

    function gridDescription(name, value, altitudeFt) {
        if (name === 'icing') {
            const severity = ['none', 'trace', 'light', 'moderate', 'severe', 'heavy'][(value >> 3) & 7] || 'unknown';
            const droplets = (value >> 6) % 3 ? ' Large-droplet indication present.' : '';
            return `Forecast icing at ${altitudeFt} ft MSL: ${severity}.${droplets}`;
        }
        if (name === 'turbulence') return `Forecast turbulence at ${altitudeFt} ft MSL: eddy dissipation rate ×100 approximately ${value * 7}.`;
        if (name.startsWith('radar')) return `NEXRAD precipitation reflectivity class ${value}; higher classes and warmer colors indicate stronger returns. Not for tactical avoidance.`;
        if (name === 'lightning') return `Detected lightning strike-count class ${value & 7}; warmer colors indicate more strikes.`;
        if (name === 'cloudTops') return `Estimated cloud-top altitude class ${value}; warmer colors indicate higher tops.`;
        return '';
    }

    function gridFeatures(decoder, grid, altitudeFt, name, frameMs) {
        const output = [];
        for (const productId of grid.products) {
            let blocks = decoder.grids.get(productId) || new Map();
            if (name.startsWith('radar') && frameMs && decoder.gridHistory) {
                const history = decoder.gridHistory.get(productId) || new Map();
                const times = [...new Set([...history.values()].map((item) => item.timeMs))].filter((time) => time <= frameMs);
                const selected = times.length ? Math.max(...times) : 0;
                blocks = new Map([...history].filter(([, item]) => item.timeMs === selected));
            }
            for (const block of blocks.values()) {
                if (grid.levels && block.altitudeFt !== altitudeFt) continue;
                if (!block.bins) continue;
                const bounds = F.blockBounds(block.blockNumber, block.scale, block.south);
                for (let row = 0; row < 4; row++) {
                    for (let column = 0; column < 32;) {
                        const value = block.bins[row * 32 + column];
                        let end = column + 1;
                        while (end < 32 && block.bins[row * 32 + end] === value) end++;
                        const color = grid.color(value);
                        if (color) {
                            const north = bounds.north - row * bounds.binLat;
                            const south = north - bounds.binLat;
                            const west = bounds.west + column * bounds.binLon;
                            const east = bounds.west + end * bounds.binLon;
                            const middle = (north + south) / 2;
                            const stripe = [[west, middle], [east, middle]]
                                .map((coordinate) => ol.proj.fromLonLat(coordinate));
                            output.push(feature(new ol.geom.LineString(stripe), {
                                color, opacity: grid.opacity || 0.65, receivedMs: block.rxMs || block.timeMs || 0,
                                html: `<b>${escapeHtml(F.PRODUCT_NAMES[productId])}</b>` +
                                    `<div>${escapeHtml(gridDescription(name, value, block.altitudeFt || altitudeFt))}</div>` +
                                    `<div><b>Product time:</b> ${escapeHtml(formatUtc(block.timeMs))}<br><b>Received:</b> ${escapeHtml(formatUtc(block.rxMs))}<br><b>Expires:</b> ${escapeHtml(formatUtc(block.expiresMs))}</div>`,
                            }));
                        }
                        column = end;
                    }
                }
            }
        }
        return output;
    }

    function addBottomToolbar(map) {
        const toolbar = document.createElement('div');
        toolbar.className = 'ol-unselectable fisb-bottom-toolbar';
        toolbar.style.cssText = 'position:absolute;left:50%;bottom:.55em;transform:translateX(-50%);z-index:20000;display:flex;align-items:center;justify-content:center;gap:6px;max-width:calc(100% - 24px);padding:5px 7px;border-radius:5px;background:#ffffffee;color:#111;box-shadow:0 1px 6px #0007;font:11px/1.3 sans-serif;flex-wrap:wrap';
        toolbar.addEventListener('click', (event) => event.stopPropagation());
        map.getTargetElement().appendChild(toolbar);
        return toolbar;
    }

    function mountControl(map, element, toolbar) {
        if (toolbar) toolbar.appendChild(element); else map.addControl(new ol.control.Control({ element }));
    }

    function addAltitudeControl(map, state, refresh, toolbar) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable fisb-altitude';
        element.style.cssText = 'position:relative;padding:2px 4px;white-space:nowrap';
        element.innerHTML = '<label>FIS-B altitude <select></select></label>';
        const select = element.querySelector('select');
        for (const altitude of F.ALTITUDES_FT) {
            const option = document.createElement('option');
            option.value = altitude;
            option.textContent = `${altitude / 1000}k ft`;
            option.selected = altitude === state.altitudeFt;
            select.appendChild(option);
        }
        select.addEventListener('change', () => { state.altitudeFt = +select.value; refresh(); });
        mountControl(map, element, toolbar);
    }

    function addHealthControl(map, connection, toolbar) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable fisb-health';
        element.style.cssText = 'position:relative;color:#111;padding:2px 5px;min-width:88px;white-space:nowrap';
        const render = () => {
            const age = connection.lastMessageMs ? Date.now() - connection.lastMessageMs : Infinity;
            const healthy = connection.state === 'open' && age < 15000;
            const state = connection.state === 'error' ? 'Stream error' : healthy ? 'FIS-B live' : connection.state === 'open' ? 'Waiting for uplink' : 'Connecting';
            element.innerHTML = `<b style="color:${healthy ? '#16833b' : connection.state === 'error' ? '#c62828' : '#8a5a00'}">● ${state}</b><br>${connection.lastMessageMs ? ageLabel(age) : 'No packet yet'}`;
            element.title = connection.error || 'Live UAT/FIS-B stream health and age of the newest received uplink.';
        };
        render();
        const timer = setInterval(() => { if (!document.hidden) render(); }, 1000);
        mountControl(map, element, toolbar);
        return () => clearInterval(timer);
    }

    function addWeatherControls(map, layers, toolbar) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable fisb-weather-controls';
        element.style.cssText = 'position:relative;display:flex;align-items:center;gap:6px;color:#111;padding:2px 4px;white-space:nowrap';
        element.innerHTML = '<label>View <select><option value="custom">Custom</option><option value="airport">Airport weather</option><option value="convective">Convective</option><option value="ifr">IFR planning</option><option value="clear">Clear FIS-B</option></select></label><label>Opacity <input type="range" min="15" max="100" step="5" style="width:90px;vertical-align:middle"></label>';
        const select = element.querySelector('select');
        const opacity = element.querySelector('input');
        const gridNames = ['radarConus', 'radarRegional', 'lightning', 'cloudTops', 'icing', 'turbulence'];
        const presets = {
            airport: ['metar', 'taf', 'pirep', 'notam', 'winds', 'stations'],
            convective: ['radarRegional', 'radarConus', 'lightning', 'cloudTops', 'sigmet', 'cwa', 'pirep'],
            ifr: ['metar', 'taf', 'pirep', 'airmet', 'sigmet', 'icing', 'turbulence', 'winds'],
            clear: [],
        };
        opacity.value = String(Math.round(100 * +(localStorage.getItem('fisbGridOpacity') || .65)));
        const applyOpacity = () => {
            const value = +opacity.value / 100;
            localStorage.setItem('fisbGridOpacity', value);
            for (const name of gridNames) layers[name].setOpacity(value);
        };
        select.addEventListener('change', () => {
            if (select.value === 'custom') return;
            const visible = new Set(presets[select.value]);
            for (const [name, item] of Object.entries(layers)) item.setVisible(visible.has(name));
            localStorage.setItem('fisbWeatherPreset', select.value);
        });
        opacity.addEventListener('input', applyOpacity);
        const saved = localStorage.getItem('fisbWeatherPreset');
        if (presets[saved]) select.value = saved;
        applyOpacity();
        element.addEventListener('click', (event) => event.stopPropagation());
        mountControl(map, element, toolbar);
    }

    function addRadarTimeline(map, state, decoder, refresh, layers) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable ol-control fisb-timeline';
        element.style.cssText = 'left:50%;bottom:4.5em;transform:translateX(-50%);background:#fff;color:#111;padding:5px 8px;font:11px/1.35 sans-serif;box-shadow:0 1px 4px #0005;min-width:260px;display:none';
        const button = document.createElement('button');
        const slider = document.createElement('input');
        const label = document.createElement('span');
        button.type = 'button'; button.textContent = '▶'; button.title = 'Animate recent NEXRAD frames';
        slider.type = 'range'; slider.min = '0'; slider.max = '0'; slider.value = '0'; slider.style.width = '150px';
        label.textContent = ' No recent radar frames';
        element.appendChild(button); element.appendChild(slider); element.appendChild(label);
        let frames = [], playing = null;
        const select = (index) => {
            if (!frames.length) { state.radarFrameMs = null; label.textContent = ' No recent radar frames'; return; }
            slider.value = String(Math.max(0, Math.min(index, frames.length - 1)));
            state.radarFrameMs = frames[+slider.value];
            label.textContent = ` ${formatUtc(state.radarFrameMs)} (${+slider.value + 1}/${frames.length})`;
            refresh();
        };
        state.updateRadarTimeline = () => {
            const next = [...new Set([63, 64].flatMap((id) => [...(decoder.gridHistory.get(id) || new Map()).values()].map((item) => item.timeMs)))].sort((a, b) => a - b);
            const wasLive = !state.radarFrameMs || state.radarFrameMs === frames[frames.length - 1];
            frames = next; slider.max = String(Math.max(0, frames.length - 1));
            if (frames.length && wasLive) { state.radarFrameMs = frames[frames.length - 1]; slider.value = slider.max; }
            label.textContent = frames.length ? ` ${formatUtc(state.radarFrameMs || frames[frames.length - 1])} (${+slider.value + 1}/${frames.length})` : ' No recent radar frames';
        };
        slider.addEventListener('input', () => select(+slider.value));
        button.addEventListener('click', () => {
            if (playing) { clearInterval(playing); playing = null; button.textContent = '▶'; return; }
            if (frames.length < 2) return;
            button.textContent = 'Ⅱ';
            playing = setInterval(() => select((+slider.value + 1) % frames.length), 900);
        });
        const updateVisibility = () => {
            const visible = layers.radarConus.getVisible() || layers.radarRegional.getVisible();
            element.style.display = visible ? '' : 'none';
            if (!visible && playing) { clearInterval(playing); playing = null; button.textContent = '▶'; }
        };
        layers.radarConus.on('change:visible', updateVisibility);
        layers.radarRegional.on('change:visible', updateVisibility);
        updateVisibility();
        element.addEventListener('click', (event) => event.stopPropagation());
        state.updateRadarTimeline();
        map.addControl(new ol.control.Control({ element }));
        return () => { if (playing) clearInterval(playing); };
    }

    function addAircraftWeatherControl(map, decoder) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable ol-control fisb-aircraft-weather';
        element.style.cssText = 'left:.5em;bottom:3.5em;background:#fff;color:#111;padding:6px 8px;font:11px/1.4 sans-serif;box-shadow:0 1px 4px #0005;max-width:310px;display:none';
        const render = () => {
            const aircraft = typeof SelectedPlane !== 'undefined' ? SelectedPlane : null;
            if (!aircraft || !aircraft.position) { element.style.display = 'none'; return; }
            const position = [aircraft.position[1], aircraft.position[0]];
            const observations = [...decoder.texts.values()].filter((item) => item.kind === 'METAR').map((item) => {
                const station = F.stationPosition(item.id, decoder); return { item, range: distanceNm(position, station) };
            }).filter((entry) => entry.range <= 75).sort((a, b) => a.range - b.range).slice(0, 3);
            const hazards = [...decoder.reports.values()].map((report) => {
                const outline = F.reportOutlines(report)[0];
                const point = outline && (outline.center || outline.points && outline.points[0]) || F.stationPosition(report.location, decoder);
                return { report, range: distanceNm(position, point) };
            }).filter((entry) => entry.range <= 100 && ['sigmet', 'airmet', 'tfr', 'cwa'].includes(F.reportCategory(entry.report))).sort((a, b) => a.range - b.range);
            const name = aircraft.flight || aircraft.registration || aircraft.icao || 'Selected aircraft';
            const altitude = aircraft.altitude === 'ground' ? 'ground' : Number.isFinite(+aircraft.altitude) ? `${(+aircraft.altitude).toLocaleString()} ft` : 'altitude unknown';
            element.innerHTML = `<b>${escapeHtml(name)} · nearby FIS-B</b><br>${escapeHtml(altitude)}<br>` +
                (observations.length ? observations.map(({ item, range }) => `${escapeHtml(item.id)} ${escapeHtml(item.category || '')} · ${range.toFixed(0)} NM`).join('<br>') : 'No METAR within 75 NM') +
                `<br><b>${hazards.length} advisories within 100 NM</b><br><small>Strategic situational awareness only; verify operationally.</small>`;
            element.style.display = 'block';
        };
        render();
        const timer = setInterval(() => { if (!document.hidden) render(); }, 2000);
        map.addControl(new ol.control.Control({ element }));
        return () => clearInterval(timer);
    }

    function addLegendControl(map, toolbar) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable fisb-legend';
        element.style.cssText = 'position:relative;color:#111;font:12px/1.4 sans-serif;text-align:left';
        element.innerHTML = `<button type="button" title="Open the FIS-B interpretation guide" style="display:block;width:auto;height:32px;padding:0 10px;border:1px solid #555;border-radius:4px;background:#fff;color:#111;font-weight:bold;box-shadow:0 1px 5px #0007;cursor:pointer">FIS-B legend</button>
          <div class="fisb-legend-panel" style="display:none;position:absolute;left:50%;bottom:38px;transform:translateX(-50%);width:min(430px,80vw);max-height:65vh;overflow:auto;background:#fff;border:1px solid #555;border-radius:3px;padding:9px;box-shadow:0 2px 8px #0006">
            <div style="display:flex;justify-content:space-between"><b>FIS-B interpretation guide</b><button type="button" class="fisb-legend-close" aria-label="Close">×</button></div>
            <p><a href="fisb-console.html" target="_blank" rel="noopener">Open the live decoded FIS-B console ↗</a></p>
            <p><b>Advisory use only.</b> FIS-B supports strategic situational awareness, not close tactical maneuvering around weather. Product age can exceed the displayed age; verify NOTAMs, TFRs, and critical weather through FAA/FSS/ATC.</p>
            <b>Stations and observations</b>
            <p><span style="color:#24a148">●</span> METAR VFR &nbsp; <span style="color:#1976d2">●</span> MVFR &nbsp; <span style="color:#e53935">●</span> IFR &nbsp; <span style="color:#b42fb4">●</span> LIFR<br>
            <b>T</b> TAF forecast &nbsp; <b style="color:#e88b00">◆</b> routine PIREP (UA) &nbsp; <b style="color:#d7191c;font-size:15px">◆!</b> urgent PIREP (UUA)<br><b>W</b> winds/temperature aloft &nbsp; <b>▲</b> broadcasting UAT ground station</p>
            <b>Airspace and advisories</b>
            <p><span style="color:#d22">N</span> NOTAM: operational notice. <span style="color:#f00">T</span> TFR: temporary restriction.<br>
            <span style="color:#e60">S</span> SIGMET: significant hazardous weather. <span style="color:#d90">A</span> AIRMET/G-AIRMET: moderate or widespread hazards.<br>
            <span style="color:#a4c">C</span> CWA: short-duration Center warning. <span style="color:#777">U</span> SUA: special-use airspace.</p>
            <b>Gridded weather</b>
            <p><b>NEXRAD:</b> <span style="color:#5d5">━ light</span> <span style="color:#fe0">━ moderate</span> <span style="color:#f90">━ strong</span> <span style="color:#e00">━ very strong</span> <span style="color:#d0d">━ extreme</span>. Reflectivity is delayed and is not a tactical avoidance display.<br>
            <b>Lightning:</b> yellow through magenta represents increasing strike-count classes (1, 2, 3–5, 6–10, 11–15, 16+).<br>
            <b>Cloud tops:</b> cooler colors are lower estimated tops; warmer colors are higher, roughly 1,500 through 24,000+ ft.<br>
            <b>Icing:</b> <span style="color:#bef">━ trace</span> <span style="color:#7bf">━ light</span> <span style="color:#36d">━ moderate</span> <span style="color:#a0c">━ severe</span> <span style="color:#208">━ heavy</span> at the selected MSL altitude.<br>
            <b>Turbulence:</b> <span style="color:#cf7">━ lower</span> <span style="color:#ed3">━</span> <span style="color:#f93">━</span> <span style="color:#e01">━</span> <span style="color:#400">━ stronger</span>; values represent eddy dissipation rate ×100 at the selected MSL altitude.</p>
            <p>Hover map features for decoded text and details. A blank layer can mean that product or altitude is not currently present in the received broadcast.</p>
          </div>`;
        const button = element.querySelector('button');
        const panel = element.querySelector('.fisb-legend-panel');
        const close = element.querySelector('.fisb-legend-close');
        button.addEventListener('click', () => { panel.style.display = panel.style.display === 'none' ? 'block' : 'none'; });
        close.addEventListener('click', () => { panel.style.display = 'none'; });
        element.addEventListener('click', (event) => event.stopPropagation());
        if (toolbar) toolbar.appendChild(element); else map.getTargetElement().appendChild(element);
    }

    function addLayerTooltips(layers) {
        const apply = () => {
            const labels = document.querySelectorAll('.layer-switcher label');
            for (const label of labels) {
                for (const [name, item] of Object.entries(layers)) {
                    if (label.textContent.trim() === item.get('title') || label.textContent.trim().startsWith(item.get('baseTitle'))) {
                        label.title = item.get('statusText') || LAYER_HELP[name];
                        label.classList.toggle('fisb-unavailable', item.get('featureCount') === 0);
                        const input = label.querySelector('input');
                        if (input) input.disabled = item.get('featureCount') === 0;
                    }
                }
            }
        };
        apply();
        if (root.MutationObserver) {
            const observer = new root.MutationObserver(apply);
            observer.observe(document.body, { childList: true, subtree: true });
            setTimeout(() => observer.disconnect(), 30000);
        }
    }

    function addPopup(map, layers) {
        const target = map.getTargetElement();
        const popup = document.createElement('div');
        popup.className = 'readsbee-fisb-popup';
        popup.style.cssText = 'display:none;position:absolute;z-index:10000;max-width:480px;max-height:320px;overflow:auto;background:#fff;color:#111;border:1px solid #555;border-radius:3px;padding:8px;font:12px sans-serif;white-space:normal';
        let pinned = false;
        popup.addEventListener('click', (event) => { event.stopPropagation(); pinned = true; });
        target.appendChild(popup);
        const featureAt = (pixel) => {
            const direct = map.forEachFeatureAtPixel(
                pixel, (candidate) => candidate.get('fisb') && candidate,
                { hitTolerance: 12 }
            );
            if (direct) return direct;
            // Text-only point symbols are not consistently hit-detectable in tar1090's
            // compact canvas renderer. Fall back to screen-distance from visible points.
            let nearest = null, nearestDistance = 18;
            const segmentDistance = (point, start, end) => {
                const dx = end[0] - start[0], dy = end[1] - start[1];
                const lengthSquared = dx * dx + dy * dy;
                if (!lengthSquared) return Math.hypot(point[0] - start[0], point[1] - start[1]);
                const amount = Math.max(0, Math.min(1, ((point[0] - start[0]) * dx + (point[1] - start[1]) * dy) / lengthSquared));
                return Math.hypot(point[0] - (start[0] + amount * dx), point[1] - (start[1] + amount * dy));
            };
            for (const item of Object.values(layers)) {
                if (!item.getVisible()) continue;
                for (const candidate of item.getSource().getFeatures()) {
                    const geometry = candidate.getGeometry && candidate.getGeometry();
                    if (!geometry || typeof geometry.getCoordinates !== 'function') continue;
                    const coordinates = geometry.getCoordinates();
                    if (!coordinates) continue;
                    let distance = Infinity;
                    if (typeof coordinates[0] === 'number') {
                        const candidatePixel = map.getPixelFromCoordinate(coordinates);
                        if (candidatePixel) distance = Math.hypot(candidatePixel[0] - pixel[0], candidatePixel[1] - pixel[1]);
                    } else {
                        for (let index = 1; index < coordinates.length; index++) {
                            const start = map.getPixelFromCoordinate(coordinates[index - 1]);
                            const end = map.getPixelFromCoordinate(coordinates[index]);
                            if (start && end) distance = Math.min(distance, segmentDistance(pixel, start, end));
                        }
                    }
                    if (distance < nearestDistance) { nearest = candidate; nearestDistance = distance; }
                }
            }
            return nearest;
        };
        const show = (found, pixel) => {
            if (!found) { popup.style.display = 'none'; return; }
            popup.innerHTML = found.get('html') || escapeHtml(found.get('label'));
            popup.querySelectorAll('pre').forEach((report) => {
                report.style.whiteSpace = 'pre-wrap';
                report.style.overflowWrap = 'anywhere';
                report.style.wordBreak = 'normal';
                report.style.maxWidth = '100%';
            });
            popup.style.left = `${Math.max(4, Math.min(pixel[0] + 12, target.clientWidth - 300))}px`;
            popup.style.top = `${Math.max(4, Math.min(pixel[1] + 12, target.clientHeight - 180))}px`;
            popup.style.display = 'block';
        };
        map.on('pointermove', (event) => {
            if (pinned || event.dragging) return;
            const found = featureAt(event.pixel);
            target.style.cursor = found ? 'pointer' : '';
            show(found, event.pixel);
        });
        map.on('singleclick', (event) => {
            const found = featureAt(event.pixel);
            pinned = !!found;
            show(found, event.pixel);
        });
        return {
            showFeature(found) {
                if (!found) return;
                pinned = true;
                const geometry = found.getGeometry(), extent = geometry.getExtent();
                if (geometry.getType() === 'Point') map.getView().setCenter(geometry.getCoordinates());
                else map.getView().fit(extent, { padding: [80, 80, 80, 80], maxZoom: 10, duration: 350 });
                const center = [(extent[0] + extent[2]) / 2, (extent[1] + extent[3]) / 2];
                setTimeout(() => show(found, map.getPixelFromCoordinate(center)), 400);
            },
        };
    }

    function defaultEventUrl() {
        const script = [...document.scripts].find((item) => /fisbLayers(?:_[a-f0-9]+)?\.js(?:\?|$)/.test(item.src));
        return script ? new URL('events', script.src).toString() : '/fisb/events';
    }

    function attach(map, options) {
        options = options || {};
        const decoder = new F.Decoder();
        const state = { altitudeFt: +(localStorage.getItem('fisbAltitudeFt') || 8000) };
        const point = (symbol) => (candidate) => pointStyle(candidate.get('symbol') || symbol, candidate.get('color') || '#555', candidate.get('fontSize') || 14);
        const advisory = (symbol) => (candidate) => {
            const geometry = candidate.getGeometry && candidate.getGeometry();
            return geometry && geometry.getType() === 'Point'
                ? pointStyle(symbol, candidate.get('color') || '#777')
                : shapeStyle(candidate.get('color') || '#777');
        };
        const grid = (candidate) => {
            const color = candidate.get('color');
            const rgba = colorWithOpacity(color, candidate.get('opacity') || .65);
            return new ol.style.Style({ stroke: new ol.style.Stroke({ color: rgba, width: 5 }) });
        };

        const layers = {
            metar: layer('FIS-B · METAR', point(SYMBOLS.metar)),
            taf: layer('FIS-B · TAF', point(SYMBOLS.taf)),
            pirep: layer('FIS-B · PIREP', point(SYMBOLS.pirep)),
            notam: layer('FIS-B · NOTAM', advisory(SYMBOLS.notam)),
            tfr: layer('FIS-B · TFR', advisory(SYMBOLS.tfr)),
            sigmet: layer('FIS-B · SIGMET', advisory(SYMBOLS.sigmet)),
            airmet: layer('FIS-B · AIRMET / G-AIRMET', advisory(SYMBOLS.airmet)),
            cwa: layer('FIS-B · CWA', advisory(SYMBOLS.cwa)),
            sua: layer('FIS-B · SUA', advisory(SYMBOLS.sua)),
            winds: layer('FIS-B · Winds aloft', point(SYMBOLS.winds)),
            radarConus: layer('FIS-B · NEXRAD CONUS', grid),
            radarRegional: layer('FIS-B · NEXRAD regional', grid),
            lightning: layer('FIS-B · Lightning', grid),
            cloudTops: layer('FIS-B · Cloud tops', grid),
            icing: layer('FIS-B · Icing', grid),
            turbulence: layer('FIS-B · Turbulence', grid),
            stations: layer('FIS-B · Ground stations', point(SYMBOLS.stations)),
        };
        if (localStorage.getItem('layer_fisb_nexrad_radar') === 'true') {
            if (localStorage.getItem('layer_fisb_nexrad_conus') === null) layers.radarConus.setVisible(true);
            if (localStorage.getItem('layer_fisb_nexrad_regional') === null) layers.radarRegional.setVisible(true);
        }
        for (const [name, item] of Object.entries(layers)) item.set('help', LAYER_HELP[name]);
        const layerItems = Object.values(layers);
        let layerGroup = null;
        if (options.group && options.group.getLayers) {
            layerGroup = new ol.layer.Group({
                name: 'fisb', title: 'FIS-B / UAT weather', fold: 'open',
                layers: new ol.Collection(layerItems),
            });
            options.group.getLayers().push(layerGroup);
        } else {
            layerItems.forEach((item) => map.addLayer(item));
        }

        let timer = null;
        let popupController = null, focusLayer = null, focusComplete = false;
        const updateLayerStatus = () => {
            const now = Date.now();
            let total = 0;
            for (const [name, item] of Object.entries(layers)) {
                const features = item.getSource().getFeatures();
                const received = features.map((candidate) => Number(candidate.get('receivedMs'))).filter((value) => value > 0);
                const newest = received.length ? Math.max(...received) : 0;
                const age = newest ? now - newest : Infinity;
                const stale = features.length > 0 && age > STALE_AFTER_MS;
                const availability = features.length ? `${features.length} feature${features.length === 1 ? '' : 's'} · ${ageLabel(age)}${stale ? ' · stale' : ''}` : 'No current received data';
                const baseTitle = item.get('baseTitle');
                item.set('title', `${baseTitle} (${features.length}${newest ? ` · ${ageLabel(age).replace(' old', '')}` : ''})`);
                item.set('featureCount', features.length);
                item.set('newestMs', newest);
                item.set('stale', stale);
                item.set('statusText', `${LAYER_HELP[name]} Current status: ${availability}.`);
                if (typeof item.setOpacity === 'function') item.setOpacity(stale ? 0.45 : 1);
                total += features.length;
            }
            if (layerGroup) layerGroup.set('title', `FIS-B / UAT weather (${total})`);
        };
        const requestedKey = new URLSearchParams(location.search).get('fisbKey');
        const focusRequestedFeature = () => {
            if (!requestedKey || focusComplete || !map || !popupController) return;
            let found = null;
            for (const item of Object.values(layers)) { found = item.getSource().getFeatures().find((candidate) => candidate.get('fisbKey') === requestedKey); if (found) { item.setVisible(true); break; } }
            if (!found) return;
            focusComplete = true;
            if (!focusLayer) { focusLayer = new ol.layer.Vector({ source: new ol.source.Vector(), style: new ol.style.Style({ stroke: new ol.style.Stroke({ color: '#fff200', width: 6 }), fill: new ol.style.Fill({ color: '#fff20033' }), image: new ol.style.Circle({ radius: 13, fill: new ol.style.Fill({ color: '#fff20033' }), stroke: new ol.style.Stroke({ color: '#fff200', width: 4 }) }) }) }); focusLayer.setZIndex(9999); map.addLayer(focusLayer); }
            focusLayer.getSource().clear(); focusLayer.getSource().addFeature(new ol.Feature(found.getGeometry().clone()));
            popupController.showFeature(found);
        };
        const refresh = () => {
            clearTimeout(timer);
            timer = setTimeout(() => {
                layers.metar.getSource().clear(); layers.metar.getSource().addFeatures(textFeatures(decoder, 'METAR', SYMBOLS.metar, '#888'));
                layers.taf.getSource().clear(); layers.taf.getSource().addFeatures(textFeatures(decoder, 'TAF', SYMBOLS.taf, '#268'));
                layers.pirep.getSource().clear(); layers.pirep.getSource().addFeatures(textFeatures(decoder, 'PIREP', SYMBOLS.pirep, '#e80'));
                layers.winds.getSource().clear(); layers.winds.getSource().addFeatures(textFeatures(decoder, 'WINDS', SYMBOLS.winds, '#168'));
                const reports = {
                    notam: reportFeatures(decoder, (r) => [8, 16, 17].includes(r.productId) && F.reportCategory(r) !== 'national-security', PRODUCT_COLORS.notam, true),
                    tfr: reportFeatures(decoder, (r) => [18, 19].includes(r.productId) && F.reportCategory(r) !== 'national-security', PRODUCT_COLORS.tfr, true),
                    sigmet: reportFeatures(decoder, (r) => r.productId === 12, PRODUCT_COLORS.sigmet),
                    airmet: reportFeatures(decoder, (r) => [11, 14].includes(r.productId), PRODUCT_COLORS.airmet),
                    cwa: reportFeatures(decoder, (r) => r.productId === 15, PRODUCT_COLORS.cwa),
                    sua: reportFeatures(decoder, (r) => r.productId === 13, PRODUCT_COLORS.sua),
                };
                for (const name in reports) { layers[name].getSource().clear(); layers[name].getSource().addFeatures(reports[name]); }
                const gridDefinitions = Object.assign({}, F.GRIDS, {
                    radarConus: Object.assign({}, F.GRIDS.radar, { products: [64] }),
                    radarRegional: Object.assign({}, F.GRIDS.radar, { products: [63] }),
                });
                for (const name of ['radarConus', 'radarRegional', 'lightning', 'cloudTops', 'icing', 'turbulence']) {
                    layers[name].getSource().clear();
                    layers[name].getSource().addFeatures(gridFeatures(decoder, gridDefinitions[name], state.altitudeFt, name, name.startsWith('radar') ? state.radarFrameMs : null));
                }
                const stations = [];
                for (const station of decoder.stations.values()) {
                    stations.push(feature(new ol.geom.Point(project([station.lat, station.lon])), {
                        color: '#222', symbol: SYMBOLS.stations,
                        fisbKey: `station:${station.key}`,
                        receivedMs: station.lastSeenMs || station.rxMs || 0,
                        html: `<b>FIS-B ground station</b><pre>${station.lat.toFixed(4)}, ${station.lon.toFixed(4)}\nSite ${station.tisbSiteId}\n${station.uplinks} uplinks</pre>`,
                    }));
                }
                layers.stations.getSource().clear(); layers.stations.getSource().addFeatures(stations);
                if (state.updateRadarTimeline) state.updateRadarTimeline();
                updateLayerStatus();
                localStorage.setItem('fisbAltitudeFt', state.altitudeFt);
                focusRequestedFeature();
            }, 200);
        };

        decoder.on(refresh);
        const events = new EventSource(options.eventUrl || defaultEventUrl());
        const connection = { state: 'connecting', lastMessageMs: 0, error: null };
        events.onopen = () => { connection.state = 'open'; connection.error = null; };
        events.onerror = () => { connection.state = 'error'; connection.error = 'EventSource connection failed'; };
        events.addEventListener('replay-complete', () => {
            decoder.expire(Date.now());
            refresh();
        });
        events.onmessage = (event) => {
            let message;
            try { message = JSON.parse(event.data); } catch (_) { return; }
            if (!message.hex || message.hex.length !== 1104) return;
            connection.lastMessageMs = Date.now();
            const payload = F.deinterleave(message.hex);
            decoder.ingestUplink(payload, { timestampMs: message.received_ms });
        };
        const expiryTimer = setInterval(() => decoder.expire(Date.now()), 30000);
        try { addLayerTooltips(layers); } catch (error) { console.warn('FIS-B layer tooltips unavailable', error); }
        let uiTimer = null, stopHealthControl = null, stopRadarTimeline = null, stopAircraftWeather = null;
        let uiAttached = false;
        const attachMapUi = () => {
            const readyMap = map || (options.getMap && options.getMap());
            if (!readyMap || uiAttached) return false;
            map = readyMap;
            uiAttached = true;
            let toolbar = null;
            try { toolbar = addBottomToolbar(map); } catch (error) { console.warn('FIS-B toolbar unavailable', error); }
            try { addAltitudeControl(map, state, refresh, toolbar); } catch (error) { console.warn('FIS-B altitude control unavailable', error); }
            try { stopHealthControl = addHealthControl(map, connection, toolbar); } catch (error) { console.warn('FIS-B health control unavailable', error); }
            try { addWeatherControls(map, layers, toolbar); } catch (error) { console.warn('FIS-B weather controls unavailable', error); }
            try { addLegendControl(map, toolbar); } catch (error) { console.warn('FIS-B legend unavailable', error); }
            try { stopRadarTimeline = addRadarTimeline(map, state, decoder, refresh, layers); } catch (error) { console.warn('FIS-B radar timeline unavailable', error); }
            try { stopAircraftWeather = addAircraftWeatherControl(map, decoder); } catch (error) { console.warn('FIS-B aircraft weather unavailable', error); }
            try { popupController = addPopup(map, layers); } catch (error) { console.warn('FIS-B popup unavailable', error); }
            const params = new URLSearchParams(location.search);
            const hasLocation = params.has('fisbLat') && params.has('fisbLon');
            const lat = Number(params.get('fisbLat')), lon = Number(params.get('fisbLon'));
            const hasZoom = params.has('fisbZoom');
            const zoom = Number(params.get('fisbZoom'));
            if (hasLocation && Number.isFinite(lat) && Number.isFinite(lon)) {
                map.getView().setCenter(ol.proj.fromLonLat([lon, lat]));
                if (hasZoom && Number.isFinite(zoom)) map.getView().setZoom(zoom);
            }
            focusRequestedFeature();
            if (uiTimer) { clearInterval(uiTimer); uiTimer = null; }
            return true;
        };
        if (!attachMapUi()) uiTimer = setInterval(attachMapUi, 100);
        return {
            decoder, layers, layerGroup, events, connection, refresh, attachMapUi,
            close: () => { events.close(); clearInterval(expiryTimer); if (uiTimer) clearInterval(uiTimer); if (stopHealthControl) stopHealthControl(); if (stopRadarTimeline) stopRadarTimeline(); if (stopAircraftWeather) stopAircraftWeather(); },
        };
    }

    root.ReadsbeeFisbTar1090 = { attach };

    if (typeof FisbEnabled !== 'undefined' && FisbEnabled) {
        root.readsbeeFisb = attach(typeof OLMap !== 'undefined' ? OLMap : null, {
            eventUrl: typeof FisbEventsUrl !== 'undefined' ? FisbEventsUrl : defaultEventUrl(),
            group: typeof layers_group !== 'undefined' ? layers_group : null,
            getMap: () => typeof OLMap !== 'undefined' ? OLMap : null,
        });
    }
})(window);
