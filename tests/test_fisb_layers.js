'use strict';

const assert = require('assert');
const path = require('path');

global.window = global;
global.Fisb = require(path.join(__dirname, '..', 'html', 'fisb.js'));
global.localStorage = {
    values: new Map(),
    getItem(key) { return this.values.has(key) ? this.values.get(key) : null; },
    setItem(key, value) { this.values.set(key, String(value)); },
};

function element() {
    const select = { appendChild() {}, addEventListener() {}, value: '8000' };
    return {
        style: {}, appendChild() {}, addEventListener() {},
        querySelector(name) { return name === 'select' ? select : null; },
        set innerHTML(value) { this._html = value; }, get innerHTML() { return this._html; },
    };
}
global.document = { scripts: [], createElement: element };

class VectorSource { clear() {} addFeatures() {} }
class VectorLayer {
    constructor(options) { this.source = options.source; this.visible = options.visible; this.properties = {}; }
    set(key, value) { this.properties[key] = value; }
    get(key) { return this.properties[key]; }
    setZIndex() {}
    setVisible(value) { this.visible = value; }
    getVisible() { return this.visible; }
    on() {}
    getSource() { return this.source; }
}
class Passthrough { constructor(options) { Object.assign(this, options); } }
class Feature extends Passthrough { get(key) { return this[key]; } }

global.ol = {
    source: { Vector: VectorSource }, layer: { Vector: VectorLayer }, Feature,
    style: { Style: Passthrough, Text: Passthrough, Fill: Passthrough, Stroke: Passthrough },
    // Match tar1090's compact OpenLayers bundle: Polygon is not exported.
    geom: { Point: Passthrough, LineString: Passthrough },
    proj: { fromLonLat: (coordinate) => coordinate },
    control: { Control: Passthrough },
    color: { asArray: () => [0, 0, 0, 1] },
};

class FakeEventSource {
    constructor(url) { this.url = url; }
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
const attached = global.ReadsbeeFisbTar1090.attach(map, { eventUrl: '/test/events' });
assert.strictEqual(map.layers.length, 16);
assert.strictEqual(new Set(map.layers.map((item) => item.get('name'))).size, 16);
assert.ok(map.layers.every((item) => item.get('type') === 'overlay'));
assert.strictEqual(attached.events.url, '/test/events');
attached.close();
assert.ok(attached.events.closed);
console.log('tar1090 FIS-B adapter smoke tests passed');
