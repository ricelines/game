// Offer a reopened world when the current engine cannot continue.
function offerReopen(text, url) {
  if (document.querySelector("#engine-recovery")) return;
  const dialog = document.createElement("dialog");
  dialog.id = "engine-recovery";
  const message = document.createElement("p");
  message.textContent = text;
  const reload = document.createElement("button");
  reload.textContent = "Reopen world";
  reload.style.padding = "12px 20px";
  reload.addEventListener("click", () => {
    if (url.href === location.href) location.reload();
    else location.replace(url);
  });
  dialog.addEventListener("cancel", (action) => action.preventDefault());
  dialog.setAttribute("aria-label", "World interrupted");
  dialog.append(message, reload);
  document.body.append(dialog);
  dialog.showModal();
}

// Godot needs a fresh engine after WebGL loss. Keep recovery usable outside its canvas.
window.addEventListener(
  "webglcontextlost",
  (event) => {
    if (event.target.id !== "canvas") return;
    event.preventDefault();
    event.stopImmediatePropagation();
    const url = new URL(location.href);
    url.searchParams.set("quality", "low");
    offerReopen(
      "The browser stopped the 3D view. Reopen the world with lighter graphics.",
      url,
    );
  },
  { capture: true },
);

// The threaded engine decodes models and images off the main thread. It needs
// cross-origin isolation and a large shared memory, which some browsers (notably
// some iPhones) refuse; those, and any device where it failed to start for this
// release, get the single-threaded engine. ?threads=0 asks for it directly.
const threadsFailedKey = "ambergris-threads-failed";
let threadedExecutable = "";

function threadsAllowed(threaded) {
  if (new URLSearchParams(location.search).get("threads") === "0") return false;
  if (!self.crossOriginIsolated) return false;
  try {
    if (localStorage.getItem(threadsFailedKey) === threaded.config.executable)
      return false;
  } catch {
    // Storage can be unavailable in a restricted browsing session.
  }
  try {
    // Ask for the engine's shared memory before downloading the engine.
    new WebAssembly.Memory({
      initial: 1,
      maximum: threaded.memory_pages,
      shared: true,
    });
  } catch {
    return false;
  }
  return true;
}

function loadScript(src) {
  return new Promise((resolve, reject) => {
    const script = document.createElement("script");
    script.src = src;
    script.onload = resolve;
    script.onerror = () => reject(new Error(`Could not load ${src}`));
    document.head.append(script);
  });
}

async function chooseEngine(engines) {
  let threads = threadsAllowed(engines.threads);
  if (threads) {
    threadedExecutable = engines.threads.config.executable;
    try {
      await loadScript(threadedExecutable + ".js");
      return { config: engines.threads.config, threads };
    } catch (error) {
      console.error(error);
      threads = false;
    }
  }
  try {
    await loadScript(engines.single.config.executable + ".js");
  } catch (error) {
    offerReopen(
      "The game could not be downloaded. Check the connection.",
      new URL(location.href),
    );
    throw error;
  }
  return { config: engines.single.config, threads };
}

function reopenSingleThreaded(error) {
  console.error("The threaded engine failed to start", error);
  try {
    localStorage.setItem(threadsFailedKey, threadedExecutable);
  } catch {
    // The address below still selects the single-threaded engine.
  }
  const url = new URL(location.href);
  url.searchParams.set("threads", "0");
  location.replace(url);
}

// Let the first engine download pass through the worker as well as later visits.
async function startBundleCache() {
  if (!("serviceWorker" in navigator)) return;
  try {
    const registration =
      await navigator.serviceWorker.register("bundle-cache.js");
    const worker =
      registration.installing || registration.waiting || registration.active;
    if (
      worker &&
      worker.state !== "activated" &&
      worker.state !== "redundant"
    ) {
      await new Promise((resolve) =>
        worker.addEventListener("statechange", () => {
          if (worker.state === "activated" || worker.state === "redundant")
            resolve();
        }),
      );
    }
  } catch {
    // Use the content-addressed HTTP cache when service workers are unavailable.
  }
}

async function startCachedGame(engine, threads, options) {
  // A stalled registration must not hold the loading screen indefinitely.
  await Promise.race([
    startBundleCache(),
    new Promise((resolve) => setTimeout(resolve, 2000)),
  ]);
  if (!threads) return engine.startGame(options);
  // Godot's loader drops some start failures, such as refused shared memory,
  // as uncaught errors while its start promise stays pending.
  let fail;
  const failed = new Promise((resolve, reject) => {
    fail = (event) => reject(event.reason || event.error || event);
  });
  window.addEventListener("unhandledrejection", fail);
  window.addEventListener("error", fail);
  try {
    return await Promise.race([engine.startGame(options), failed]);
  } catch (error) {
    reopenSingleThreaded(error);
    // Keep the loading screen while the page reopens.
    return new Promise(() => {});
  } finally {
    window.removeEventListener("unhandledrejection", fail);
    window.removeEventListener("error", fail);
  }
}
