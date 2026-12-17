// Hosts fpvdroid.wasm (web/fpvdroid_web.cpp). Its main thread serves libusb's proxied WebUSB calls and the stream's
// bulk-IN reads; it never blocks.
// Page -> worker: {t:'cmd', text}, {t:'ack'} (a frame was painted).
// Worker -> page: {t:'ready'}, {t:'fatal', msg}, {t:'ev', json}, {t:'frame', buf, w, h, ts}, {t:'log', text}.
import createFpvDroid from './fpvdroid.js';
import { wsdrBulkIn } from './wsdr_bulkin.js';

const queue = [];
let mod = null;
const handle = (m) => {
  if (m.t === 'cmd') {
    const p = mod.stringToNewUTF8(m.text);
    mod._kp_cmd(p);
    mod._free(p);
  } else if (m.t === 'ack') mod._kp_frame_ack();
};
self.onmessage = ({ data }) => (mod ? handle(data) : queue.push(data));

// The stream's bulk-IN reader: wifi-sdr's web/site/wsdr_bulkin.js (src/bulkin_js.h has the contract), copied beside
// this file by scripts/build-web.sh. Its reads land only in slots the stream has released (a stream that pauses is
// never overwritten), and its start() waits for the first batch to be posted.
const bulk = { M: null };
const { wsdrBulkStart, wsdrBulkStop } = wsdrBulkIn(() => bulk.M, (text) => self.postMessage({ t: 'log', text }));

try {
  const m = await createFpvDroid({
    wsdrBulkStart,
    wsdrBulkStop,
    onEvent: (json) => self.postMessage({ t: 'ev', json }),
    onFrame: (u8, w, h, ts) => self.postMessage({ t: 'frame', buf: u8.buffer, w, h, ts }, [u8.buffer]),
    print: (text) => self.postMessage({ t: 'log', text }),
    printErr: (text) => self.postMessage({ t: 'log', text }),
  });
  bulk.M = m;
  m._kp_init();
  mod = m;
  self.postMessage({ t: 'ready' });
  for (const q of queue.splice(0)) handle(q);
} catch (e) {
  self.postMessage({ t: 'fatal', msg: String(e?.message ?? e) });
}
