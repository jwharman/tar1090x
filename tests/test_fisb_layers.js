'use strict';

const assert = require('assert');
const path = require('path');

global.window = global;
global.location = { search: '' };
global.Fisb = require(path.join(__dirname, '..', 'html', 'fisb.js'));
global.localStorage = {
    values: new Map(),
    getItem(key) { return this.values.has(key) ? this.values.get(key) : null; },
    setItem(key, value) { this.values.set(key, String(value)); },
};

function element() {
    const select = { appendChild() {}, addEventListener() {}, value: '8000' };
    const input = { addEventListener() {}, value: '65' };
    const button = { style: {}, addEventListener() {} };
    const panel = { style: { display: 'none' } };
    const close = { style: {}, addEventListener() {} };
    return {
        style: {}, appendChild() {}, addEventListener() {}, classList: { toggle() {} },
        querySelector(name) {
            if (name === 'select') return select;
            if (name === 'input') return input;
            if (name === 'button') return button;
            if (name === '.fisb-legend-panel') return panel;
            if (name === '.fisb-legend-close') return close;
            return null;
        },
        set innerHTML(value) { this._html = value; }, get innerHTML() { return this._html; },
    };
}
global.document = { scripts: [], body: element(), createElement: element, querySelectorAll() { return []; } };

class VectorSource {
    constructor() { this.features = []; }
    clear() { this.features = []; }
    addFeatures(items) { this.features.push(...items); }
    getFeatures() { return this.features; }
}
class VectorLayer {
    constructor(options) { this.source = options.source; this.visible = options.visible; this.style = options.style; this.properties = {}; }
    set(key, value) { this.properties[key] = value; }
    get(key) { return this.properties[key]; }
    setZIndex() {}
    setVisible(value) { this.visible = value; }
    setOpacity(value) { this.opacity = value; }
    getVisible() { return this.visible; }
    on() {}
    getSource() { return this.source; }
}
class Collection {
    constructor(items) { this.items = items || []; }
    push(item) { this.items.push(item); }
    getLength() { return this.items.length; }
}
class GroupLayer extends VectorLayer {
    constructor(options) { super(options); this.collection = options.layers; Object.assign(this.properties, options); }
    getLayers() { return this.collection; }
}
class Passthrough { constructor(options) { Object.assign(this, options); } }
class Feature extends Passthrough { get(key) { return this[key]; } }

global.ol = {
    Collection, source: { Vector: VectorSource }, layer: { Vector: VectorLayer, Group: GroupLayer }, Feature,
    style: { Style: Passthrough, Text: Passthrough, Fill: Passthrough, Stroke: Passthrough },
    // Match tar1090's compact OpenLayers bundle: Polygon is not exported.
    geom: { Point: Passthrough, LineString: Passthrough },
    proj: { fromLonLat: (coordinate) => coordinate },
    control: { Control: Passthrough },
};

class FakeEventSource {
    constructor(url) { this.url = url; this.listeners = {}; }
    addEventListener(name, listener) { this.listeners[name] = listener; }
    dispatch(name) { if (this.listeners[name]) this.listeners[name]({ data: '{}' }); }
    close() { this.closed = true; }
}
global.EventSource = FakeEventSource;

require(path.join(__dirname, '..', 'html', 'fisbLayers.js'));

const map = {
    layers: [], controls: [],
    addLayer(item) { this.layers.push(item); },
    addControl(item) { this.controls.push(item); },
    getTargetElement() { return element(); },
    on() {}, forEachFeatureAtPixel() { return null; },
};
const parent = new GroupLayer({ layers: new Collection() });
const attached = global.ReadsbeeFisbTar1090.attach(map, { eventUrl: '/test/events', group: parent });
assert.strictEqual(map.layers.length, 0);
assert.strictEqual(parent.getLayers().getLength(), 1);
assert.strictEqual(attached.layerGroup.get('title'), 'FIS-B / UAT weather');
assert.strictEqual(new Set(Object.values(attached.layers).map((item) => item.get('name'))).size, 17);
assert.ok(attached.layers.radarConus);
assert.ok(attached.layers.radarRegional);
assert.ok(Object.values(attached.layers).every((item) => item.get('type') === 'overlay'));
assert.match(attached.layers.radarConus.get('help'), /CONUS NEXRAD/);
assert.match(attached.layers.radarRegional.get('help'), /Regional NEXRAD/);
assert.match(attached.layers.turbulence.get('help'), /eddy dissipation rate/);
assert.strictEqual(attached.layers.metar.get('baseTitle'), 'FIS-B · METAR');
const urgentPirepStyle = attached.layers.pirep.style({ get(key) { return key === 'symbol' ? '◆!' : key === 'color' ? '#d7191c' : key === 'fontSize' ? 17 : undefined; } });
assert.strictEqual(urgentPirepStyle.text.text, '◆!');
assert.strictEqual(urgentPirepStyle.text.font, 'bold 17px sans-serif');
assert.strictEqual(urgentPirepStyle.text.fill.color, '#d7191c');
const turbulenceStyle = attached.layers.turbulence.style({
    get(key) { return key === 'color' ? '#cf7' : key === 'opacity' ? 0.6 : undefined; },
});
assert.strictEqual(turbulenceStyle.stroke.color, 'rgba(204,255,119,0.6)');
assert.strictEqual(attached.events.url, '/test/events');
assert.strictEqual(attached.connection.state, 'connecting');
attached.events.dispatch('replay-complete');
attached.close();
assert.ok(attached.events.closed);
console.log('tar1090 FIS-B adapter smoke tests passed');
