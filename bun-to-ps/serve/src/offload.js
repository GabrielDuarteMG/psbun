// psbun-serve CPU offload: a fixed pool of Workers with a bounded queue and per-task timeout.
// Protocol: {id, data} -> {id, ok, result | error}. GPL-3.0-or-later.

export class OverloadedError extends Error {
  constructor() {
    super("worker pool queue is full");
    this.name = "OverloadedError";
  }
}

export class TimeoutError extends Error {
  constructor(ms) {
    super(`worker task timed out after ${ms} ms`);
    this.name = "TimeoutError";
  }
}

export function createWorkerPool({ url, size, timeoutMs, maxQueue = size * 64 }) {
  const queue = [];
  const slots = [];
  let nextId = 1;
  let closed = false;

  const spawn = (slot) => {
    slot.worker = new Worker(url);
    slot.worker.onmessage = ({ data }) => {
      const task = slot.task;
      if (!task || data?.id !== task.id) return;
      finish(slot);
      if (data.ok) task.resolve(data.result);
      else task.reject(new Error(String(data.error)));
    };
    slot.worker.onerror = (event) => {
      const task = slot.task;
      if (!task) return;
      finish(slot);
      task.reject(new Error(String(event?.message ?? "worker error")));
    };
  };

  const finish = (slot) => {
    clearTimeout(slot.timer);
    slot.task = null;
    pump();
  };

  const pump = () => {
    for (const slot of slots) {
      if (slot.task || !queue.length || closed) continue;
      const task = (slot.task = queue.shift());
      slot.timer = setTimeout(() => {
        slot.task = null;
        slot.worker.terminate();
        spawn(slot);
        task.reject(new TimeoutError(timeoutMs));
        pump();
      }, timeoutMs);
      slot.worker.postMessage({ id: task.id, data: task.data });
    }
  };

  for (let i = 0; i < size; i++) {
    const slot = { worker: null, task: null, timer: null };
    spawn(slot);
    slots.push(slot);
  }

  return {
    run(data) {
      if (closed) return Promise.reject(new Error("worker pool is closed"));
      if (queue.length >= maxQueue) return Promise.reject(new OverloadedError());
      return new Promise((resolve, reject) => {
        queue.push({ id: nextId++, data, resolve, reject });
        pump();
      });
    },
    close() {
      closed = true;
      for (const slot of slots) {
        clearTimeout(slot.timer);
        slot.task?.reject(new Error("worker pool is closed"));
        slot.worker.terminate();
      }
      for (const task of queue.splice(0)) task.reject(new Error("worker pool is closed"));
    },
  };
}
