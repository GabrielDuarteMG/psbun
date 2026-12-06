// Contract fixture worker: busy-loops data.ms milliseconds, then answers. GPL-3.0-or-later.
self.onmessage = ({ data: { id, data } }) => {
  const end = performance.now() + (data.ms ?? 0);
  while (performance.now() < end);
  postMessage({ id, ok: true, result: { done: true } });
};
