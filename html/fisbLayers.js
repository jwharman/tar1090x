/* FIS-B layers for tar1090/OpenLayers. Requires fisb.js and fisb_stations.js. */
(function (root) {
    'use strict';

    const ol = root.ol;
    const F = root.Fisb;
    if (!ol || !F) throw new Error('tar1090-fisb requires OpenLayers and fisb.js');

    const METAR_COLORS = { VFR: '#24a148', MVFR: '#1976d2', IFR: '#e53935', LIFR: '#b42fb4' };
    const PRODUCT_COLORS = { notam: '#d22', tfr: '#f00', sigmet: '#e60', airmet: '#d90', cwa: '#a4c', sua: '#777' };
    const SYMBOLS = { metar: '●', taf: 'T', pirep: '◆', notam: 'N', tfr: 'T', sigmet: 'S', airmet: 'A', cwa: 'C', sua: 'U', winds: 'W', stations: '▲' };

    const escapeHtml = (value) => String(value == null ? '' : value)
        .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    const project = (latLon) => ol.proj.fromLonLat([latLon[1], latLon[0]]);

    function pointStyle(symbol, color) {
        return new ol.style.Style({
            text: new ol.style.Text({
                text: symbol, font: 'bold 14px sans-serif', fill: new ol.style.Fill({ color }),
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
        return `<b>${escapeHtml(report.product || F.PRODUCT_NAMES[report.productId] || 'FIS-B')}</b>` +
            (report.location ? ` · ${escapeHtml(report.location)}` : '') +
            `<pre>${escapeHtml((report.text || '').trim() + alt)}</pre>`;
    }

    function reportFeatures(decoder, predicate, color) {
        const output = [];
        for (const report of decoder.reports.values()) {
            if (!predicate(report)) continue;
            const outlines = [...F.reportOutlines(report).values()];
            for (const outline of outlines) {
                const geometry = outlineGeometry(outline);
                if (geometry) output.push(feature(geometry, { color, html: reportHtml(report, outline), label: report.product }));
            }
            if (!outlines.length) {
                const position = report.location && F.stationPosition(report.location, decoder);
                if (position) output.push(feature(new ol.geom.Point(project(position)), { color, html: reportHtml(report), label: report.product }));
            }
        }
        return output;
    }

    function textFeatures(decoder, kind, symbol, color) {
        const output = [];
        for (const item of decoder.texts.values()) {
            if (item.kind !== kind) continue;
            let position = F.stationPosition(item.id, decoder);
            if (kind === 'PIREP') position = F.pirepPosition(F.parsePirep(item.text), decoder);
            if (!position) continue;
            const itemColor = kind === 'METAR' ? (METAR_COLORS[item.category] || '#888') : color;
            let html = `<b>${escapeHtml(kind)} ${escapeHtml(item.id)}</b><pre>${escapeHtml(item.text)}</pre>`;
            if (kind === 'METAR' || kind === 'TAF') {
                const weather = [...decoder.texts.values()]
                    .filter((candidate) => candidate.id === item.id && (candidate.kind === 'METAR' || candidate.kind === 'TAF'))
                    .sort((a, b) => (a.kind === 'METAR' ? -1 : 1) - (b.kind === 'METAR' ? -1 : 1));
                html = weather.map((candidate) =>
                    `<b>${escapeHtml(candidate.kind)} ${escapeHtml(candidate.id)}</b><pre>${escapeHtml(candidate.text)}</pre>`
                ).join('');
            }
            output.push(feature(new ol.geom.Point(project(position)), {
                color: itemColor, symbol, label: item.id,
                html,
            }));
        }
        return output;
    }

    function gridFeatures(decoder, grid, altitudeFt) {
        const output = [];
        for (const productId of grid.products) {
            for (const block of (decoder.grids.get(productId) || new Map()).values()) {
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
                                color, opacity: grid.opacity || 0.65,
                                html: `<b>${escapeHtml(F.PRODUCT_NAMES[productId])}</b>` +
                                    (block.altitudeFt ? `<br>${block.altitudeFt} ft` : ''),
                            }));
                        }
                        column = end;
                    }
                }
            }
        }
        return output;
    }

    function addAltitudeControl(map, state, refresh) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable ol-control fisb-altitude';
        element.style.cssText = 'top:4.5em;right:.5em;background:#fff;padding:3px;font:12px sans-serif';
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
        map.addControl(new ol.control.Control({ element }));
    }

    function addLegendControl(map) {
        const element = document.createElement('div');
        element.className = 'ol-unselectable ol-control fisb-legend';
        element.style.cssText = 'right:.5em;bottom:.5em;max-height:70%;overflow:auto;background:#fff;color:#111;padding:4px 7px;font:12px/1.4 sans-serif;text-align:left';
        element.innerHTML = `<details><summary style="cursor:pointer;font-weight:bold">FIS-B legend</summary>
          <div style="min-width:220px;padding-top:4px">
            <b>Stations and reports</b><br>
            <span style="color:#24a148">●</span> METAR VFR &nbsp; <span style="color:#1976d2">●</span> MVFR &nbsp;
            <span style="color:#e53935">●</span> IFR &nbsp; <span style="color:#b42fb4">●</span> LIFR<br>
            <b>T</b> TAF &nbsp; <b style="color:#e80">◆</b> PIREP &nbsp; <b>W</b> winds aloft &nbsp; <b>▲</b> ground station<br>
            <b>Advisory outlines</b><br>
            <span style="color:#d22">N</span> NOTAM &nbsp; <span style="color:#f00">T</span> TFR &nbsp;
            <span style="color:#e60">S</span> SIGMET &nbsp; <span style="color:#d90">A</span> AIRMET<br>
            <span style="color:#a4c">C</span> CWA &nbsp; <span style="color:#777">U</span> SUA<br>
            <b>Gridded weather</b><br>
            <span style="color:#080">━</span><span style="color:#ed3">━</span><span style="color:#f93">━</span><span style="color:#e01">━</span> increasing radar/turbulence intensity<br>
            <span style="color:#7cf">━</span><span style="color:#38e">━</span><span style="color:#8040c0">━</span> icing / cloud products<br>
            Lightning uses colored stripes; icing and turbulence use the selected altitude.
          </div></details>`;
        element.addEventListener('click', (event) => event.stopPropagation());
        map.addControl(new ol.control.Control({ element }));
    }

    function addPopup(map) {
        const target = map.getTargetElement();
        const popup = document.createElement('div');
        popup.className = 'readsbee-fisb-popup';
        popup.style.cssText = 'display:none;position:absolute;z-index:10000;max-width:480px;max-height:320px;overflow:auto;background:#fff;color:#111;border:1px solid #555;border-radius:3px;padding:8px;font:12px sans-serif;white-space:normal';
        let pinned = false;
        popup.addEventListener('click', (event) => { event.stopPropagation(); pinned = true; });
        target.appendChild(popup);
        const featureAt = (pixel) => map.forEachFeatureAtPixel(pixel, (candidate) => candidate.get('fisb') && candidate);
        const show = (found, pixel) => {
            if (!found) { popup.style.display = 'none'; return; }
            popup.innerHTML = found.get('html') || escapeHtml(found.get('label'));
            popup.style.left = `${Math.min(pixel[0] + 12, target.clientWidth - 300)}px`;
            popup.style.top = `${Math.min(pixel[1] + 12, target.clientHeight - 180)}px`;
            popup.style.display = 'block';
        };
        map.on('pointermove', (event) => {
            if (pinned || event.dragging) return;
            show(featureAt(event.pixel), event.pixel);
        });
        map.on('singleclick', (event) => {
            const found = featureAt(event.pixel);
            pinned = !!found;
            show(found, event.pixel);
        });
    }

    function defaultEventUrl() {
        const script = [...document.scripts].find((item) => /fisbLayers(?:_[a-f0-9]+)?\.js(?:\?|$)/.test(item.src));
        return script ? new URL('events', script.src).toString() : '/fisb/events';
    }

    function attach(map, options) {
        options = options || {};
        const decoder = new F.Decoder();
        const state = { altitudeFt: +(localStorage.getItem('fisbAltitudeFt') || 8000) };
        const point = (symbol) => (candidate) => pointStyle(candidate.get('symbol') || symbol, candidate.get('color') || '#555');
        const area = (candidate) => shapeStyle(candidate.get('color') || '#777');
        const grid = (candidate) => {
            const color = candidate.get('color');
            const rgba = colorWithOpacity(color, candidate.get('opacity') || .65);
            return new ol.style.Style({ stroke: new ol.style.Stroke({ color: rgba, width: 5 }) });
        };

        const layers = {
            metar: layer('FIS-B · METAR', point(SYMBOLS.metar)),
            taf: layer('FIS-B · TAF', point(SYMBOLS.taf)),
            pirep: layer('FIS-B · PIREP', point(SYMBOLS.pirep)),
            notam: layer('FIS-B · NOTAM', area),
            tfr: layer('FIS-B · TFR', area),
            sigmet: layer('FIS-B · SIGMET', area),
            airmet: layer('FIS-B · AIRMET / G-AIRMET', area),
            cwa: layer('FIS-B · CWA', area),
            sua: layer('FIS-B · SUA', area),
            winds: layer('FIS-B · Winds aloft', point(SYMBOLS.winds)),
            radar: layer('FIS-B · NEXRAD radar', grid),
            lightning: layer('FIS-B · Lightning', grid),
            cloudTops: layer('FIS-B · Cloud tops', grid),
            icing: layer('FIS-B · Icing', grid),
            turbulence: layer('FIS-B · Turbulence', grid),
            stations: layer('FIS-B · Ground stations', point(SYMBOLS.stations)),
        };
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
        const refresh = () => {
            clearTimeout(timer);
            timer = setTimeout(() => {
                layers.metar.getSource().clear(); layers.metar.getSource().addFeatures(textFeatures(decoder, 'METAR', SYMBOLS.metar, '#888'));
                layers.taf.getSource().clear(); layers.taf.getSource().addFeatures(textFeatures(decoder, 'TAF', SYMBOLS.taf, '#268'));
                layers.pirep.getSource().clear(); layers.pirep.getSource().addFeatures(textFeatures(decoder, 'PIREP', SYMBOLS.pirep, '#e80'));
                layers.winds.getSource().clear(); layers.winds.getSource().addFeatures(textFeatures(decoder, 'WINDS', SYMBOLS.winds, '#168'));
                const reports = {
                    notam: reportFeatures(decoder, (r) => [8, 16, 17].includes(r.productId), PRODUCT_COLORS.notam),
                    tfr: reportFeatures(decoder, (r) => [18, 19].includes(r.productId), PRODUCT_COLORS.tfr),
                    sigmet: reportFeatures(decoder, (r) => r.productId === 12, PRODUCT_COLORS.sigmet),
                    airmet: reportFeatures(decoder, (r) => [11, 14].includes(r.productId), PRODUCT_COLORS.airmet),
                    cwa: reportFeatures(decoder, (r) => r.productId === 15, PRODUCT_COLORS.cwa),
                    sua: reportFeatures(decoder, (r) => r.productId === 13, PRODUCT_COLORS.sua),
                };
                for (const name in reports) { layers[name].getSource().clear(); layers[name].getSource().addFeatures(reports[name]); }
                for (const name of ['radar', 'lightning', 'cloudTops', 'icing', 'turbulence']) {
                    layers[name].getSource().clear();
                    layers[name].getSource().addFeatures(gridFeatures(decoder, F.GRIDS[name], state.altitudeFt));
                }
                const stations = [];
                for (const station of decoder.stations.values()) {
                    stations.push(feature(new ol.geom.Point(project([station.lat, station.lon])), {
                        color: '#222', symbol: SYMBOLS.stations,
                        html: `<b>FIS-B ground station</b><pre>${station.lat.toFixed(4)}, ${station.lon.toFixed(4)}\nSite ${station.tisbSiteId}\n${station.uplinks} uplinks</pre>`,
                    }));
                }
                layers.stations.getSource().clear(); layers.stations.getSource().addFeatures(stations);
                localStorage.setItem('fisbAltitudeFt', state.altitudeFt);
            }, 200);
        };

        decoder.on(refresh);
        const events = new EventSource(options.eventUrl || defaultEventUrl());
        const connection = { state: 'connecting', lastMessageMs: 0, error: null };
        events.onopen = () => { connection.state = 'open'; connection.error = null; };
        events.onerror = () => { connection.state = 'error'; connection.error = 'EventSource connection failed'; };
        events.onmessage = (event) => {
            let message;
            try { message = JSON.parse(event.data); } catch (_) { return; }
            if (!message.hex || message.hex.length !== 1104) return;
            connection.lastMessageMs = Date.now();
            const payload = F.deinterleave(message.hex);
            decoder.ingestUplink(payload, { timestampMs: message.received_ms });
        };
        try { addAltitudeControl(map, state, refresh); } catch (error) { console.warn('FIS-B altitude control unavailable', error); }
        try { addLegendControl(map); } catch (error) { console.warn('FIS-B legend unavailable', error); }
        try { addPopup(map); } catch (error) { console.warn('FIS-B popup unavailable', error); }
        return { decoder, layers, layerGroup, events, connection, refresh, close: () => events.close() };
    }

    root.ReadsbeeFisbTar1090 = { attach };

    if (typeof FisbEnabled !== 'undefined' && FisbEnabled) {
        root.readsbeeFisb = attach(OLMap, {
            eventUrl: typeof FisbEventsUrl !== 'undefined' ? FisbEventsUrl : defaultEventUrl(),
            group: typeof layers_group !== 'undefined' ? layers_group : null,
        });
    }
})(window);
