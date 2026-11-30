'use strict';

const assert = require('assert');
let clock = 0;
let queued = null;
global.document = { hidden: false };
global.requestAnimationFrame = (callback) => { queued = callback; };
global.performance = { now: () => clock };
require('../html/smoothMovement.js');

class Plane {
    constructor(position) { this.position = position; this.drawn = []; }
    setProjection() { this.drawn.push(this.position.slice()); }
}
const planes = [];
global.Tar1090SmoothMovement.install(Plane, () => planes, {
    now: () => clock, requestFrame: (callback) => { queued = callback; },
    duration: () => 950, maxJumpNm: () => 10,
});
const plane = new Plane([-97, 36]);
planes.push(plane);
plane.setProjection();
plane.position = [-96.99, 36.01];
plane.setProjection();
assert.deepStrictEqual(plane.position, [-96.99, 36.01], 'reported position must remain untouched');
clock = 475;
queued(clock);
assert.ok(Math.abs(plane.drawn.at(-1)[0] - -96.995) < 1e-9, 'marker should be halfway at half duration');
clock = 950;
queued(clock);
assert.deepStrictEqual(plane.drawn.at(-1), [-96.99, 36.01], 'marker should finish at reported position');
plane.position = [-80, 40];
plane.setProjection();
assert.deepStrictEqual(plane.drawn.at(-1), [-80, 40], 'large jumps must snap');
console.log('tar1090 smooth movement tests passed');
