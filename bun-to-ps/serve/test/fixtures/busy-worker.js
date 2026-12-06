// Worker for offload.test.js: busy-loops data.ms, then answers. GPL-3.0-or-later.
self.onmessage = ({ data: { id, data } }) => {
  if (data.fail) return postMessage({ id, ok: false, error: data.fail });
  const end = performance.now() + (data.ms ?? 0);
  while (performance.now() < end);
  postMessage({ id, ok: true, result: { done: true, value: data.value } });
};
