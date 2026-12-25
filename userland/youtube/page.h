/* What TubeTV tells youtube.com/tv, and what it puts into the page: for main.m and tests/mac.m. */
#import <Foundation/Foundation.h>

static NSString *const page_agent = @"Mozilla/5.0 (PS4; Leanback Shell) Cobalt/26.lts.0-qa; compatible; TubeTV/1.0";

static NSString *const page_script =
    @"(() => {"
    "const say = (...a) => { try { webkit.messageHandlers.tube.postMessage(a.map(String).join(' ')); } catch (e) {} };"
    "say('page', location.href);"
    "addEventListener('error', e => say('error:', e.message, e.filename + ':' + e.lineno));"
    "addEventListener('unhandledrejection', e => say('rejection:', e.reason));"
    "const was = console.error; console.error = (...a) => { say('console:', ...a); was.apply(console, a); };"
    /* the state of a video as it changes, for the log */
    "for (const n of ['playing', 'waiting', 'stalled', 'error', 'loadedmetadata']) document.addEventListener(n, e => {"
    "  const v = e.target; if (!(v instanceof HTMLVideoElement)) return; const q = v.getVideoPlaybackQuality();"
    "  say('video', n, v.videoWidth + 'x' + v.videoHeight, 'at', v.currentTime.toFixed(1), 'frames', q.totalVideoFrames,"
    "    'dropped', q.droppedVideoFrames, v.error ? 'error ' + v.error.code + ' ' + v.error.message : ''); }, true);"
    /* a press of the remote */
    "window.__tubeKey = (type, code, key) => { const e = new KeyboardEvent(type, { key, bubbles: true, cancelable: true });"
    "  for (const p of ['keyCode', 'which']) Object.defineProperty(e, p, { get: () => code });"
    "  (document.activeElement || document.body || document).dispatchEvent(e); };"
    "})();";
