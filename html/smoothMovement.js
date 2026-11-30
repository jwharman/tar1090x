/* Smooth live aircraft marker movement without changing received positions or tracks. */
(function (root) {
    'use strict';

    function distanceNm(a, b) {
        const rad = Math.PI / 180;
        const lat1 = a[1] * rad, lat2 = b[1] * rad;
        const dlat = (b[1] - a[1]) * rad, dlon = (b[0] - a[0]) * rad;
        const h = Math.sin(dlat / 2) ** 2 + Math.cos(lat1) * Math.cos(lat2) * Math.sin(dlon / 2) ** 2;
        return 3440.065 * 2 * Math.atan2(Math.sqrt(h), Math.sqrt(1 - h));
    }

    function install(PlaneCtor, getPlanes, options) {
        options = options || {};
        if (!PlaneCtor || PlaneCtor.prototype._smoothMovementInstalled) return null;
        const original = PlaneCtor.prototype.setProjection;
        const states = new WeakMap();
        const now = options.now || (() => root.performance.now());
        const requestFrame = options.requestFrame || ((callback) => root.requestAnimationFrame(callback));
        const enabled = options.enabled || (() => true);
        const duration = options.duration || (() => 950);
        const maxJumpNm = options.maxJumpNm || (() => 10);
        const liveMode = options.liveMode || (() => true);
        let framePending = false;

        const same = (a, b) => a && b && a[0] === b[0] && a[1] === b[1];
        const at = (state, time) => {
            if (!state.duration) return state.to.slice();
            const fraction = Math.max(0, Math.min(1, (time - state.start) / state.duration));
            return [state.from[0] + (state.to[0] - state.from[0]) * fraction,
                    state.from[1] + (state.to[1] - state.from[1]) * fraction];
        };

        function schedule() {
            if (framePending) return;
            framePending = true;
            requestFrame(animate);
        }

        function animate(time) {
            framePending = false;
            let active = false;
            for (const plane of getPlanes()) {
                const state = states.get(plane);
                if (!state || !state.duration) continue;
                plane.setProjection('smooth');
                if (time < state.start + state.duration) active = true;
                else state.duration = 0;
            }
            if (active) schedule();
        }

        PlaneCtor.prototype.setProjection = function (arg) {
            const actual = this.position;
            if (!enabled() || !liveMode() || !actual || actual.length < 2 || !Number.isFinite(actual[0]) || !Number.isFinite(actual[1])) {
                return original.call(this, arg);
            }
            const time = now();
            let state = states.get(this);
            if (!state) {
                state = { from: actual.slice(), to: actual.slice(), start: time, duration: 0 };
                states.set(this, state);
            } else if (!same(actual, state.to)) {
                const from = at(state, time);
                const jump = distanceNm(from, actual);
                const animateFor = root.document && root.document.hidden ? 0 : Math.max(0, +duration());
                state = { from: jump <= +maxJumpNm() ? from : actual.slice(), to: actual.slice(), start: time,
                          duration: jump <= +maxJumpNm() ? animateFor : 0 };
                states.set(this, state);
                if (state.duration) schedule();
            }
            const display = at(state, time);
            this.position = display;
            try { return original.call(this, arg); }
            finally { this.position = actual; }
        };
        PlaneCtor.prototype._smoothMovementInstalled = true;
        return { states, distanceNm };
    }

    root.Tar1090SmoothMovement = { install, distanceNm };
    if (typeof PlaneObject !== 'undefined' && typeof g !== 'undefined') {
        install(PlaneObject, () => g.planesOrdered || [], {
            enabled: () => typeof SmoothMovementEnabled === 'undefined' || SmoothMovementEnabled,
            duration: () => typeof SmoothMovementDuration === 'undefined' ? 950 : SmoothMovementDuration,
            maxJumpNm: () => typeof SmoothMovementMaxJumpNm === 'undefined' ? 10 : SmoothMovementMaxJumpNm,
            liveMode: () => !(replay || showTrace || pTracks || heatmap),
        });
    }
})(typeof window !== 'undefined' ? window : globalThis);
