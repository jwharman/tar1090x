// Service worker for the WebAssembly plotter (wasm1090): lets the page be
// installed as an app and open without a network. The page, the module, the
// base map, airspace and obstacle data and the aircraft database come from
// this cache first (their names change when their contents do), map tiles
// are kept as they are viewed, and live data (data/, chunks/, extras/, fisb/)
// always comes from the network.
const VERSION = 'wasm1090-v1';
const SHELL = `${VERSION}-shell`, TILES = `${VERSION}-tiles`, MAX_TILES = 3000;

self.addEventListener('install', (e) => { self.skipWaiting(); });
self.addEventListener('activate', (e) => {
    e.waitUntil(caches.keys().then((keys) => Promise.all(keys.filter((k) => !k.startsWith(VERSION)).map((k) => caches.delete(k))))
        .then(() => self.clients.claim()));
});

let trimming = false;
async function trimTiles() {
    if (trimming) return;
    trimming = true;
    try {
        const c = await caches.open(TILES), keys = await c.keys();
        for (let i = 0; i < keys.length - MAX_TILES; i++) await c.delete(keys[i]);
    } finally { trimming = false; }
}

async function cacheFirst(req, name) {
    const c = await caches.open(name), hit = await c.match(req);
    if (hit) return hit;
    const r = await fetch(req);
    if (r.ok) { c.put(req, r.clone()); if (name === TILES && Math.random() < 0.02) trimTiles(); }
    return r;
}

async function networkFirst(req) {
    const c = await caches.open(SHELL);
    try {
        const r = await fetch(req);
        if (r.ok) c.put(req, r.clone());
        return r;
    } catch (err) {
        const hit = await c.match(req, { ignoreSearch: req.mode === 'navigate' });
        if (hit) return hit;
        throw err;
    }
}

self.addEventListener('fetch', (e) => {
    const req = e.request, url = new URL(req.url);
    if (req.method !== 'GET' || url.origin !== location.origin || req.cache === 'no-store') return;
    const path = url.pathname.slice(new URL(self.registration.scope).pathname.length);
    if (/^(data|chunks|extras|fisb|globe_history)\//.test(path) || /\/fisb\//.test(url.pathname)) return;
    if (/^osm\//.test(path)) { e.respondWith(cacheFirst(req, TILES)); return; }
    if (req.mode === 'navigate' || path === '' || /^(index\.html|board\.html|config\.js|manifest\.json)$/.test(path)) { e.respondWith(networkFirst(req)); return; }
    if (/\.(wasm|bin|js|png|css)$/.test(path)) { e.respondWith(cacheFirst(req, SHELL)); return; }
});
