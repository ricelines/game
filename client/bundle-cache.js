// The exporter supplies only the public WASM and game pack for this release.
const bundles = new Set(
  AMBERGRIS_BUNDLES.map((path) => new URL(path, self.registration.scope).href),
);
const cacheName = "ambergris-game-bundles";

self.addEventListener("install", (event) =>
  event.waitUntil(self.skipWaiting()),
);
self.addEventListener("activate", (event) => {
  event.waitUntil(
    (async () => {
      try {
        const cache = await caches.open(cacheName);
        for (const request of await cache.keys()) {
          if (!bundles.has(request.url)) await cache.delete(request);
        }
      } finally {
        await self.clients.claim();
      }
    })(),
  );
});

self.addEventListener("fetch", (event) => {
  const request = event.request;
  if (request.method !== "GET" || !bundles.has(request.url)) return;
  event.respondWith(
    (async () => {
      let cache;
      try {
        cache = await caches.open(cacheName);
        const saved = await cache.match(request);
        if (saved) return saved;
      } catch {
        // Storage can be unavailable in a restricted browsing session.
      }
      const response = await fetch(request);
      if (cache && response.status === 200) {
        // Stream to Godot while the browser saves its copy. A full cache still permits play.
        event.waitUntil(cache.put(request, response.clone()).catch(() => {}));
      }
      return response;
    })(),
  );
});
